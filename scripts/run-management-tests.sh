#!/usr/bin/env bash
set -euo pipefail

: "${IDF_PATH:?Load ESP-IDF or set IDF_PATH to run the real cJSON parser tests}"
json_path="$IDF_PATH/components/json/cJSON"
test_binary=$(mktemp "${TMPDIR:-/tmp}/rlcd-management-tests.XXXXXX")
test_object=$(mktemp "${TMPDIR:-/tmp}/rlcd-json-tests.XXXXXX")
test_storage=$(mktemp -d "${TMPDIR:-/tmp}/rlcd-management-storage.XXXXXX")
trap 'rm -f "$test_binary" "$test_object"; rm -rf "$test_storage"' EXIT

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I"$json_path" -c "$json_path/cJSON.c" -o "$test_object"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/dormhub_domain/include \
    -Icomponents/dormhub_storage/include -Icomponents/dormhub_web/include \
    -Icomponents/board_support/include -I"$json_path" \
    tests/runtime/management_test.cpp tests/runtime/storage_io.cpp \
    components/dormhub_domain/model.cpp components/dormhub_storage/storage.cpp \
    components/dormhub_web/management.cpp "$test_object" \
    -Wl,--wrap=fopen,--wrap=unlink,--wrap=rename -o "$test_binary"
RLCD_TEST_STORAGE="$test_storage" "$test_binary"
