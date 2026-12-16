#!/bin/sh
#
# Check that rtl_433 reports an unknown tuner type from an rtl_tcp server
# as "Invalid" instead of reading past the end of its tuner name table.
#
# The rtl_tcp dongle-info header carries a 32-bit tuner type chosen by the
# server, rtl_433 knows names for types 0 to 6.
#
# Usage: rtltcp-tuner-test.sh [path-to-rtl_433-binary]

set -u

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
RTL_433=${1:-"$SCRIPT_DIR/../src/rtl_433"}

if [ ! -x "$RTL_433" ]; then
    echo "ERROR: rtl_433 binary not found or not executable: $RTL_433" >&2
    exit 99
fi

check_tuner() {
    tuner=$1
    expect=$2

    TCP_LOG=$(mktemp 2>/dev/null || echo /tmp/rtl_433_tuner_srv.$$.log)
    python3 "$SCRIPT_DIR/rtl_tcp_serve.py" --port 0 --bits 1 --tuner "$tuner" >"$TCP_LOG" 2>&1 &
    TCP_PID=$!

    port=""
    i=0
    while [ $i -lt 50 ]; do
        port=$(sed -n 's/^LISTENING //p' "$TCP_LOG")
        [ -n "$port" ] && break
        sleep 0.1
        i=$((i + 1))
    done
    if [ -z "$port" ]; then
        echo "ERROR: fake rtl_tcp server did not start" >&2
        kill "$TCP_PID" 2>/dev/null
        rm -f "$TCP_LOG"
        exit 1
    fi

    out=$("$RTL_433" -d "rtl_tcp:127.0.0.1:$port" -T 1 -F log 2>&1)
    kill "$TCP_PID" 2>/dev/null
    wait "$TCP_PID" 2>/dev/null
    rm -f "$TCP_LOG"

    if ! echo "$out" | grep -q "(Tuner: $expect)"; then
        echo "FAIL: tuner type $tuner, expected \"Tuner: $expect\"" >&2
        echo "$out" >&2
        exit 1
    fi
    echo "OK: tuner type $tuner reported as $expect"
}

check_tuner 6 R828D
check_tuner 7 Invalid
check_tuner 8 Invalid
check_tuner 56 Invalid
check_tuner 4294967295 Invalid
