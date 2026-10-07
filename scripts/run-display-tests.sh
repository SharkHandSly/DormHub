#!/usr/bin/env bash
set -euo pipefail
display_repo_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
display_test_dir=${1:-"$display_repo_dir/dist/display-tests"}
mkdir -p "$display_test_dir"
"${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$display_repo_dir/components/board_display" \
    "$display_repo_dir/components/board_display/rgb565_to_rlcd.cpp" \
    "$display_repo_dir/tests/runtime/display_conversion_test.cpp" \
    -o "$display_test_dir/display-conversion-test"
ASAN_OPTIONS=detect_leaks=1 "$display_test_dir/display-conversion-test"
