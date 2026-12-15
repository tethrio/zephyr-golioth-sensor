#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the native_sim build against Golioth with outgoing CoAP traffic dropped for a window.

Usage: tests/outage/run.py BUILD_DIR [START_S] [END_S] [TOTAL_S]

Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment. Exit status: 0 when the
run lasted TOTAL_S seconds and this script stopped the simulator; otherwise the simulator's own
exit status (1 if it exited early with 0), or 2 for bad arguments or a build problem.
"""

import math
import os
import subprocess
import sys
import tempfile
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


def main(argv):
    if not 2 <= len(argv) <= 5:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    build = Path(argv[1]).resolve()
    start = seconds(argv[2] if len(argv) > 2 else "30", "START_S")
    end = seconds(argv[3] if len(argv) > 3 else "90", "END_S")
    total = seconds(argv[4] if len(argv) > 4 else "150", "TOTAL_S")
    if end < start or total <= 0:
        print("need START_S <= END_S and TOTAL_S > 0", file=sys.stderr)
        return 2
    exe = build / "zephyr" / "zephyr.exe"
    if not os.access(exe, os.X_OK):
        print(f"no simulator at {exe}", file=sys.stderr)
        return 2

    here = Path(__file__).resolve().parent
    work = Path(tempfile.mkdtemp(prefix="outage-"))
    lib = work / "drop.so"
    subprocess.run(["cc", "-shared", "-fPIC", "-O2", "-Wall", "-o", str(lib), str(here / "drop.c"),
                    "-ldl"], check=True)
    log_path = work / "sim.log"
    env = dict(os.environ, DROP_START_S=str(start), DROP_END_S=str(end), LD_PRELOAD=str(lib))

    stopped_by_us = False
    began = time.monotonic()
    with open(log_path, "wb") as log:
        # The simulator writes its flash image to the working directory, so run it in work/.
        child = subprocess.Popen([str(exe)], cwd=work, env=env, stdout=log,
                                 stderr=subprocess.STDOUT)
        try:
            child.wait(timeout=total)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
            stopped_by_us = True
        except KeyboardInterrupt:
            child.kill()
            child.wait()
            log.close()
            kept = [l for l in open(log_path, errors="replace") if "psk" not in l.lower()]
            log_path.write_text("".join(kept))
            print(f"interrupted; log kept at {log_path}", file=sys.stderr)
            return 130
    ran = time.monotonic() - began

    # The SDK prints the PSK ID at start-up; keep it out of both the console and the saved log.
    with open(log_path, errors="replace") as log:
        kept = [line for line in log if "psk" not in line.lower()]
    log_path.write_text("".join(kept))
    sys.stdout.write("".join(kept))
    print(f"log (PSK lines removed): {log_path}", file=sys.stderr)

    if stopped_by_us:
        return 0
    status = child.returncode
    print(f"simulator exited on its own after {ran:.1f} s with status {status}", file=sys.stderr)
    return status if status > 0 else (128 - status if status < 0 else 1)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
