#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the native_sim build against Golioth with outgoing CoAP traffic dropped for a window.

Usage: tests/outage/run.py BUILD_DIR [START_S] [END_S] [TOTAL_S]

Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment, and START_S < END_S < TOTAL_S
so the whole outage and some time after it fall inside the run. Exit status: 0 when the simulator
was still running at TOTAL_S and this script stopped it; otherwise the simulator's own exit status
(1 if it exited with 0, 128+N if a signal N ended it), 130 on Ctrl-C, or 2 for bad arguments or a
build or launch problem.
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


def copy_filtered(src, log):
    # The SDK prints the PSK ID at start-up; such lines never reach the console or the log file.
    for raw in iter(src.readline, b""):
        line = raw.decode(errors="replace")
        if "psk" in line.lower():
            continue
        log.write(line)
        log.flush()
        sys.stdout.write(line)
        sys.stdout.flush()


def exit_status(code):
    if code < 0:
        return 128 - code
    return code if code > 0 else 1


def main(argv):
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
    env = dict(os.environ, DROP_START_S=str(start), DROP_END_S=str(end), LD_PRELOAD=str(lib))

    try:
        # The simulator writes its flash image to the working directory, so run it in work/.
        child = subprocess.Popen([str(exe)], cwd=work, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT)
    except OSError as e:
        print(f"cannot start {exe}: {e}", file=sys.stderr)
        return 2

    began = time.monotonic()
    deadline = False
    interrupted = False
    with open(log_path, "w") as log:
        copier = threading.Thread(target=copy_filtered, args=(child.stdout, log), daemon=True)
        copier.start()
        try:
            try:
                child.wait(timeout=total)
            except subprocess.TimeoutExpired:
                deadline = True
        except KeyboardInterrupt:
            interrupted = True
        finally:
            # The only place the child is stopped. The PID is not reaped before wait() returns,
            # so kill() cannot reach another process; if the child exits on its own first, the
            # signal has no effect and wait() returns its own status.
            if child.poll() is None:
                child.kill()
            while True:
                try:
                    child.wait()
                    break
                except KeyboardInterrupt:
                    interrupted = True
            copier.join()
    ran = time.monotonic() - began
    print(f"log (PSK lines removed): {log_path}", file=sys.stderr)

    if interrupted:
        print("interrupted", file=sys.stderr)
        return 130
    status = child.returncode
    if deadline and status == -signal.SIGKILL:
        # Stopped at TOTAL_S. An outside SIGKILL landing at the same moment looks the same.
        return 0
    print(f"simulator exited on its own after {ran:.1f} s with status {status}", file=sys.stderr)
    return exit_status(status)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
