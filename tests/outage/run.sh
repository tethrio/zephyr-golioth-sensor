#!/bin/sh
# SPDX-License-Identifier: MIT
# Runs the native_sim build against Golioth and drops all CoAP traffic for a window.
# Usage: tests/outage/run.sh BUILD_DIR [START_S] [END_S] [TOTAL_S]
# Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment.
set -eu
build=$(cd "${1:?build directory}" && pwd)
start=${2:-30}
end=${3:-90}
total=${4:-150}
here=$(cd "$(dirname "$0")" && pwd)
exe="$build/zephyr/zephyr.exe"
[ -x "$exe" ] || { echo "no simulator at $exe" >&2; exit 1; }
out=$(mktemp -d)
cc -shared -fPIC -O2 -Wall -o "$out/drop.so" "$here/drop.c" -ldl
cd "$out"
# The simulator runs until the timeout stops it (exit 137); any other exit is an error.
status=0
DROP_START_S=$start DROP_END_S=$end LD_PRELOAD="$out/drop.so" \
	timeout -s KILL "$total" "$exe" >"$out/sim.log" 2>&1 || status=$?
grep -v -i psk "$out/sim.log"
if [ "$status" -ne 0 ] && [ "$status" -ne 137 ]; then
	echo "simulator exited with status $status" >&2
	exit "$status"
fi
