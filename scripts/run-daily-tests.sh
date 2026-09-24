#!/usr/bin/env bash
set -euo pipefail

# Reuse the exact JSON implementation bundled with the firmware's ESP-IDF.
: "${IDF_PATH:?Source ESP-IDF export.sh first}"
daily_test_dir=$(mktemp -d "${TMPDIR:-/tmp}/rlcd-daily-tests.XXXXXX")
trap 'rm -rf "$daily_test_dir"' EXIT
"${CC:-cc}" -I"$IDF_PATH/components/json/cJSON" \
    -c "$IDF_PATH/components/json/cJSON/cJSON.c" -o "$daily_test_dir/cjson.o"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/dormhub_daily/include \
    -Icomponents/dormhub_core/include -I"$IDF_PATH/components/json/cJSON" \
    tests/runtime/daily_test.cpp tests/runtime/storage_io.cpp "$daily_test_dir/cjson.o" \
    -Wl,--wrap=fopen,--wrap=unlink,--wrap=rename,--wrap=time -o "$daily_test_dir/test"
RLCD_TEST_STORAGE="$daily_test_dir" "$daily_test_dir/test"
