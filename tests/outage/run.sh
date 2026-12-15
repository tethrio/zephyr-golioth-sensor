#!/bin/sh
# SPDX-License-Identifier: MIT
# Runs the native_sim build against Golioth and drops all CoAP traffic for a window.
# Usage: tests/outage/run.sh BUILD_DIR [START_S] [END_S] [TOTAL_S]
# Needs GOLIOTH_SAMPLE_PSK_ID and GOLIOTH_SAMPLE_PSK in the environment.
set -eu
build=${1:?build directory}
start=${2:-30}
end=${3:-90}
total=${4:-150}
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
cc -shared -fPIC -O2 -Wall -o "$out/drop.so" "$here/drop.c" -ldl
cd "$out"
DROP_START_S=$start DROP_END_S=$end LD_PRELOAD="$out/drop.so" \
	timeout -s KILL "$total" "$build/zephyr/zephyr.exe" 2>&1 | grep -v -i psk || true
