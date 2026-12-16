#!/usr/bin/env bash
# Builds every unit test app for the phyfob board (output over RTT) and
# collects the hex files in build_ut_hex/, one per test.
#
#   source tools/env.sh
#   tests/unit/build_for_board.sh            # all tests
#   tests/unit/build_for_board.sh bthome     # only the named ones
#
# The tests are written for native_sim (Linux, CI). This is the way to run
# them where native_sim is not available. Flash and read the result with
#
#   python tests/unit/run_on_board.py            # all tests
#   python tests/unit/run_on_board.py bthome     # only the named ones
#
# The app waits for an RTT reader before it prints. Do not use the SEGGER
# programs (RTT Viewer, JLinkRTTLogger) for that: they can mass-erase the
# chip, see tools/jlink_rtt.py.
#
# Flashing a test replaces the firmware on the board (the name in the UICR
# stays). Flash the firmware again afterwards.

set -u
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -W 2>/dev/null || pwd)"
cd "$repo" || exit 1

if [ -z "${ZEPHYR_BASE:-}" ]; then
    echo "ZEPHYR_BASE is not set - run 'source tools/env.sh' first" >&2
    exit 1
fi

if [ "$#" -gt 0 ]; then
    tests=("$@")
else
    tests=()
    for dir in tests/unit/*/; do
        [ -f "$dir/testcase.yaml" ] && tests+=("$(basename "$dir")")
    done
fi

mkdir -p build_ut_hex
failed=0
for name in "${tests[@]}"; do
    echo "=== $name"
    west build -b phyfob/nrf52832 -d build_ut -p always --no-sysbuild "tests/unit/$name" \
        -- "-DEXTRA_CONF_FILE=$repo/tests/unit/rtt.conf" > "build_ut_hex/$name.log" 2>&1
    code=$?
    if [ "$code" -eq 0 ] && cp build_ut/zephyr/zephyr.hex "build_ut_hex/$name.hex"; then
        # Address of the RTT control block for run_on_board.py: without it the
        # logger may pick the left-over block of the test flashed before.
        sed -n 's/^ *\(0x[0-9a-fA-F]*\) *_SEGGER_RTT *$/\1/p' build_ut/zephyr/zephyr.map \
            | head -n 1 > "build_ut_hex/$name.rtt_addr"
        warnings="$(grep -ci "warning" "build_ut_hex/$name.log")"
        echo "    ok (exit 0, $warnings line(s) with 'warning'), build_ut_hex/$name.hex"
    else
        echo "    FAILED (exit $code), see build_ut_hex/$name.log"
        failed=$((failed + 1))
    fi
done

echo "$((${#tests[@]} - failed)) of ${#tests[@]} built"
[ "$failed" -eq 0 ]
