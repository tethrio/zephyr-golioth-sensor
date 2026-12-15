#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the native_sim build against Golioth with outgoing CoAP traffic dropped for a window.

Usage: tests/outage/run.py BUILD_DIR [START_S] [END_S] [TOTAL_S]

Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment, and START_S < END_S < TOTAL_S.
Exit status: 0 when the simulator was still running at TOTAL_S and this script stopped it;
otherwise the simulator's own exit status (1 if it exited with 0, 128+N if signal N ended it);
130 or 143 if this script got SIGINT or SIGTERM; 2 for bad arguments or a build, log or launch
problem; 3 if the output could not be captured to the log file.
"""

import math
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

POLL_S = 0.2
EOF_GRACE_S = 0.5
JOIN_LIMIT_S = 5.0


def seconds(text, name):
    try:
        value = float(text)
    except ValueError:
        print(f"{name} must be a number of seconds, got {text!r}", file=sys.stderr)
        sys.exit(2)
    if not math.isfinite(value) or value < 0:
        print(f"{name} must be a finite, non-negative number, got {text!r}", file=sys.stderr)
        sys.exit(2)
    return value


def copy_filtered(src, log, secrets, errors):
    """Copies the simulator output to the log and the console, dropping credential lines.

    A line is dropped if it contains "psk" in any case or the value of either credential
    variable. Filtering happens before any write. A log write error is recorded and the pipe is
    still drained so the simulator never blocks; a console error only stops the console copy.
    """
    log_ok = True
    console_ok = True
    try:
        for raw in iter(src.readline, b""):
            line = raw.decode(errors="replace")
            if "psk" in line.lower() or any(s in line for s in secrets):
                continue
            if log_ok:
                try:
                    log.write(line)
                    log.flush()
                except OSError as e:
                    log_ok = False
                    errors.append(f"writing the log failed: {e}")
            if console_ok:
                try:
                    sys.stdout.write(line)
                    sys.stdout.flush()
                except Exception:  # noqa: BLE001 - closed or missing stdout
                    console_ok = False
    except Exception as e:  # noqa: BLE001 - any reader failure must reach the exit status
        errors.append(f"reading the simulator output failed: {e}")
        try:
            while src.read(65536):
                pass
        except Exception:  # noqa: BLE001
            pass


def exit_status(code):
    if code < 0:
        return 128 - code
    return code if code > 0 else 1


def kill_group(pgid):
    try:
        os.killpg(pgid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass


def main(argv):
    # SIGINT and SIGTERM only set a flag, so no step below can be cut short.
    got_signal = []
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda signum, frame: got_signal.append(signum))

    if not 2 <= len(argv) <= 5:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    build = Path(argv[1]).resolve()
    start = seconds(argv[2] if len(argv) > 2 else "30", "START_S")
    end = seconds(argv[3] if len(argv) > 3 else "90", "END_S")
    total = seconds(argv[4] if len(argv) > 4 else "150", "TOTAL_S")
    if not start < end < total:
        print("need START_S < END_S < TOTAL_S", file=sys.stderr)
        return 2
    exe = build / "zephyr" / "zephyr.exe"
    if not exe.is_file() or not os.access(exe, os.X_OK):
        print(f"no simulator at {exe}", file=sys.stderr)
        return 2

    here = Path(__file__).resolve().parent
    work = Path(tempfile.mkdtemp(prefix="outage-"))
    lib = work / "drop.so"
    try:
        subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-Wall", "-o", str(lib),
                        str(here / "drop.c"), "-ldl"], check=True)
    except (OSError, subprocess.CalledProcessError) as e:
        print(f"cannot build the drop library: {e}", file=sys.stderr)
        return 2
    log_path = work / "sim.log"
    try:
        log = open(log_path, "w")
    except OSError as e:
        print(f"cannot open {log_path}: {e}", file=sys.stderr)
        return 2
    env = dict(os.environ, DROP_START_S=str(start), DROP_END_S=str(end), LD_PRELOAD=str(lib))
    secrets = [v for v in (os.environ.get("GOLIOTH_SAMPLE_PSK_ID"),
                           os.environ.get("GOLIOTH_SAMPLE_PSK")) if v and len(v) >= 4]

    errors = []
    try:
        if got_signal:
            print("interrupted before launch", file=sys.stderr)
            return 128 + got_signal[0]
        try:
            # The simulator writes its flash image to the working directory, so run it in work/.
            # Its own session makes it and anything it starts one process group to stop.
            child = subprocess.Popen([str(exe)], cwd=work, env=env, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, start_new_session=True)
        except OSError as e:
            print(f"cannot start {exe}: {e}", file=sys.stderr)
            return 2
        began = time.monotonic()
        reader = threading.Thread(target=copy_filtered, args=(child.stdout, log, secrets, errors),
                                  daemon=True)
        reader.start()

        deadline = False
        while not got_signal:
            remaining = began + total - time.monotonic()
            if remaining <= 0:
                deadline = True
                break
            try:
                child.wait(timeout=min(remaining, POLL_S))
                break
            except subprocess.TimeoutExpired:
                pass

        # The PID is not reaped until wait() returns, so the group ID cannot be reused here. If
        # the child already exited on its own, it is a zombie, SIGKILL has no effect on it and
        # wait() returns its own status.
        if child.returncode is None:
            kill_group(child.pid)
        child.wait()
        ran = time.monotonic() - began
        reader.join(EOF_GRACE_S)
        if reader.is_alive():
            # Something the simulator started still holds the pipe open. The group still exists
            # while it does, so the ID is still ours.
            kill_group(child.pid)
            reader.join(JOIN_LIMIT_S)
            if reader.is_alive():
                errors.append(f"output still open {JOIN_LIMIT_S:.0f} s after the simulator stopped")
    finally:
        try:
            log.close()
        except OSError as e:
            if not errors:
                errors.append(f"writing the log failed: {e}")
    print(f"log (credential lines removed): {log_path}", file=sys.stderr)
    for e in errors:
        print(e, file=sys.stderr)

    if got_signal:
        print("interrupted", file=sys.stderr)
        return 128 + got_signal[0]
    if errors:
        return 3
    status = child.returncode
    if deadline and status == -signal.SIGKILL:
        # Stopped at TOTAL_S. An outside SIGKILL landing at the same moment looks the same.
        return 0
    print(f"simulator exited on its own after {ran:.1f} s with status {status}", file=sys.stderr)
    return exit_status(status)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
