#!/usr/bin/env bash
set -euo pipefail

environment_test_dir=$(mktemp -d "${TMPDIR:-/tmp}/rlcd-environment-tests.XXXXXX")
trap 'rm -rf "$environment_test_dir"' EXIT
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/environment_stubs -Itests/runtime/stubs \
    -Icomponents/dormhub_environment/include -Icomponents/board_support/include \
    -Icomponents/dormhub_core/include -Icomponents/dormhub_storage/include \
    tests/runtime/environment_test.cpp -o "$environment_test_dir/test"
"$environment_test_dir/test"
