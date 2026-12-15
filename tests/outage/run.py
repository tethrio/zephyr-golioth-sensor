#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the native_sim build against Golioth with outgoing CoAP traffic dropped for a window.

Usage: tests/outage/run.py BUILD_DIR [START_S] [END_S] [TOTAL_S]

Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment, and START_S < END_S < TOTAL_S.
Exit status: 0 when the simulator was still running at TOTAL_S and this script stopped it;
otherwise the simulator's own exit status (1 if it exited with 0, 128+N if signal N ended it);
130 or 143 if this script got SIGINT or SIGTERM; 2 for bad arguments or a build, log or launch
problem; 3 if the output could not be captured to the log file or the process group could not be
stopped.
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
JOIN_LIMIT_S = 5.0
COMPILE_LIMIT_S = 60.0
MAX_LINE = 64 * 1024
CREDENTIAL_VARS = (b"GOLIOTH_SAMPLE_PSK_ID", b"GOLIOTH_SAMPLE_PSK")
MIN_SECRET = 4

secrets = []


def redact(data):
    for s in secrets:
        data = data.replace(s, b"[redacted]")
    return data


def say(text):
    """Writes a message to stderr directly, so a broken stderr is never flushed again at exit."""
    try:
        os.write(2, redact(text.encode(errors="replace")) + b"\n")
    except OSError:
        pass


def secret_line(line):
    return b"psk" in line.lower() or any(s in line for s in secrets)


def write_all(fd, data):
    while data:
        data = data[os.write(fd, data):]


def copy_filtered(src_fd, log_fd, errors):
    """Copies the simulator output to the log and the console, dropping credential lines.

    Works on raw bytes. A line is dropped if it contains "psk" in any case or the value of either
    credential variable; a line longer than MAX_LINE is dropped whole. Filtering happens before
    any write. A log write error is recorded and the pipe is still drained so the simulator never
    blocks; a console error only stops the console copy. This thread alone writes and closes the
    log.
    """
    log_ok = True
    console_ok = True

    def emit(line):
        nonlocal log_ok, console_ok
        if log_ok:
            try:
                write_all(log_fd, line)
            except OSError as e:
                log_ok = False
                errors.append(f"writing the log failed: {e}")
        if console_ok:
            try:
                write_all(1, line)
            except OSError:
                console_ok = False

    try:
        pending = b""
        overlong = False
        while True:
            chunk = os.read(src_fd, 65536)
            if not chunk:
                break
            pending += chunk
            while True:
                cut = pending.find(b"\n")
                if cut < 0:
                    if len(pending) > MAX_LINE:
                        pending = b""
                        overlong = True
                    break
                line, pending = pending[:cut + 1], pending[cut + 1:]
                if overlong or len(line) > MAX_LINE:
                    overlong = False
                    emit(b"[line over 64 KiB dropped]\n")
                elif not secret_line(line):
                    emit(line)
        if overlong:
            emit(b"[line over 64 KiB dropped]\n")
        elif pending and not secret_line(pending):
            emit(pending + b"\n")
    except Exception as e:  # noqa: BLE001 - any reader failure must reach the exit status
        errors.append(f"reading the simulator output failed: {e}")
        try:
            while os.read(src_fd, 65536):
                pass
        except Exception:  # noqa: BLE001
            pass
    finally:
        try:
            os.close(log_fd)
        except OSError as e:
            if log_ok:
                errors.append(f"writing the log failed: {e}")


def exit_status(code):
    if code < 0:
        return 128 - code
    return code if code > 0 else 1


def stop_group(pgid, errors):
    """SIGKILLs the process group. Call only while its leader is not yet reaped."""
    try:
        os.killpg(pgid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    except PermissionError as e:
        errors.append(f"could not stop the process group: {e}")


def exited(pid):
    """True once the child has exited, without reaping it, so its PID stays reserved."""
    return os.waitid(os.P_PID, pid, os.WEXITED | os.WNOHANG | os.WNOWAIT) is not None


def build_drop_library(here, lib, env, got_signal):
    """Compiles drop.so in a supervised subprocess. Returns an error message or None."""
    try:
        cc = subprocess.Popen(["cc", "-shared", "-fPIC", "-O2", "-Wall", "-o", str(lib),
                               str(here / "drop.c"), "-ldl"], env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, start_new_session=True)
    except OSError as e:
        return f"cannot build the drop library: {e}"
    began = time.monotonic()
    while True:
        try:
            out = cc.communicate(timeout=POLL_S)[0]
            break
        except subprocess.TimeoutExpired:
            if got_signal or time.monotonic() - began > COMPILE_LIMIT_S:
                stop_group(cc.pid, [])
                cc.wait()
                if got_signal:
                    return "compiler stopped"
                return f"compiler still running after {COMPILE_LIMIT_S:.0f} s"
    if cc.returncode != 0:
        lines = [ln for ln in out.splitlines() if not secret_line(ln)]
        return "cannot build the drop library:\n" + b"\n".join(lines).decode(errors="replace")
    return None


def setup(argv, got_signal):
    """Checks arguments and prepares the run. Returns (status, message) or (None, settings)."""
    if not 2 <= len(argv) <= 5:
        return 2, __doc__.strip().splitlines()[2]
    values = []
    for text, name in ((argv[2] if len(argv) > 2 else "30", "START_S"),
                       (argv[3] if len(argv) > 3 else "90", "END_S"),
                       (argv[4] if len(argv) > 4 else "150", "TOTAL_S")):
        try:
            value = float(text)
        except ValueError:
            return 2, f"{name} must be a number of seconds, got {text!r}"
        if not math.isfinite(value) or value < 0:
            return 2, f"{name} must be a finite, non-negative number, got {text!r}"
        values.append(value)
    start, end, total = values
    if not start < end < total:
        return 2, "need START_S < END_S < TOTAL_S"
    exe = Path(argv[1]).resolve() / "zephyr" / "zephyr.exe"
    if not exe.is_file() or not os.access(exe, os.X_OK):
        return 2, f"no simulator at {exe}"

    try:
        work = Path(tempfile.mkdtemp(prefix="outage-"))
    except OSError as e:
        return 2, f"cannot create a work directory: {e}"
    lib = work / "drop.so"
    plain_env = {k: v for k, v in os.environb.items() if k not in CREDENTIAL_VARS}
    problem = build_drop_library(Path(__file__).resolve().parent, lib, plain_env, got_signal)
    if problem:
        return 2, problem
    log_path = work / "sim.log"
    try:
        log_fd = os.open(log_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW |
                         os.O_CLOEXEC, 0o600)
    except OSError as e:
        return 2, f"cannot open {log_path}: {e}"
    env = dict(os.environb)
    env.update({b"DROP_START_S": str(start).encode(), b"DROP_END_S": str(end).encode(),
                b"LD_PRELOAD": bytes(lib)})
    return None, (exe, work, log_path, log_fd, env, total)


def main(argv):
    # SIGINT and SIGTERM only set a flag, so no step below can be cut short.
    got_signal = []
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda signum, frame: got_signal.append(signum))
    secrets.extend(v for v in (os.environb.get(n) for n in CREDENTIAL_VARS)
                   if v and len(v) >= MIN_SECRET)

    status, result = setup(argv, got_signal)
    if got_signal:
        say("interrupted before launch")
        return 128 + got_signal[0]
    if status is not None:
        say(result)
        return status
    exe, work, log_path, log_fd, env, total = result

    try:
        # The simulator writes its flash image to the working directory, so run it in work/.
        # Its own session makes it and anything it starts one process group to stop.
        child = subprocess.Popen([str(exe)], cwd=work, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, start_new_session=True)
    except OSError as e:
        os.close(log_fd)
        if got_signal:
            return 128 + got_signal[0]
        say(f"cannot start {exe}: {e}")
        return 2
    began = time.monotonic()
    errors = []
    reader = None
    deadline = False
    try:
        thread = threading.Thread(target=copy_filtered,
                                  args=(child.stdout.fileno(), log_fd, errors), daemon=True)
        thread.start()
        reader = thread
        while not got_signal:
            if exited(child.pid):
                break
            remaining = began + total - time.monotonic()
            if remaining <= 0:
                deadline = True
                break
            time.sleep(min(remaining, POLL_S))
    except Exception as e:  # noqa: BLE001 - the group below must be stopped whatever happened
        errors.append(f"supervising the simulator failed: {e}")
    finally:
        ran = time.monotonic() - began
        # The leader is alive or an unreaped zombie here, so its PID, and with it the group ID,
        # cannot be reused yet. Anything left in the group is stopped before the leader is
        # reaped; a leader that already exited keeps its own status.
        stop_group(child.pid, errors)
        try:
            child.wait(timeout=JOIN_LIMIT_S)
        except subprocess.TimeoutExpired:
            errors.append(f"simulator still running {JOIN_LIMIT_S:.0f} s after SIGKILL")
    if reader is None:
        os.close(log_fd)
    else:
        reader.join(JOIN_LIMIT_S)
        if reader.is_alive():
            errors.append(f"output still open, or the log or console blocked, "
                          f"{JOIN_LIMIT_S:.0f} s after the simulator stopped; a process outside "
                          "its group may hold the output")

    say(f"log (credential lines removed): {log_path}")
    for e in list(errors):
        say(e)
    if got_signal:
        say("interrupted")
        return 128 + got_signal[0]
    if errors or child.returncode is None:
        return 3
    status = child.returncode
    if deadline and status == -signal.SIGKILL:
        # Stopped at TOTAL_S. An outside SIGKILL landing at the same moment looks the same.
        return 0
    say(f"simulator exited on its own after {ran:.1f} s with status {status}")
    return exit_status(status)


if __name__ == "__main__":
    # os._exit skips interpreter shutdown, so a blocked log or broken console cannot hold up the
    # exit or change its status.
    os._exit(main(sys.argv))
