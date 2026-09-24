#!/usr/bin/env bash
set -euo pipefail

time_test_binary=$(mktemp "${TMPDIR:-/tmp}/rlcd-time-tests.XXXXXX")
trap 'rm -f "$time_test_binary"' EXIT
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/board_support/include \
    tests/runtime/time_sync_test.cpp -Wl,--wrap=time -o "$time_test_binary"
"$time_test_binary"
