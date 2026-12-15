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
# Run the simulator in the background and stop it ourselves after TOTAL_S seconds, so a crash
# or an early exit can be told apart from the planned stop.
DROP_START_S=$start DROP_END_S=$end LD_PRELOAD="$out/drop.so" "$exe" >"$out/sim.log" 2>&1 &
pid=$!
elapsed=0
while [ "$elapsed" -lt "$total" ] && kill -0 "$pid" 2>/dev/null; do
	sleep 1
	elapsed=$((elapsed + 1))
done
stopped_by_us=0
if kill -0 "$pid" 2>/dev/null; then
	kill -KILL "$pid"
	stopped_by_us=1
fi
status=0
wait "$pid" || status=$?
grep -v -i psk "$out/sim.log" || true
if [ "$stopped_by_us" -eq 1 ]; then
	exit 0
fi
echo "simulator exited on its own after ${elapsed}s with status $status" >&2
exit $((status == 0 ? 1 : status))
