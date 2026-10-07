#!/usr/bin/env bash
set -euo pipefail
mp3_repo_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
mp3_test_binary=$(mktemp "${TMPDIR:-/tmp}/dormhub-mp3-eof-tests.XXXXXX")
trap 'rm -f "$mp3_test_binary"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$mp3_repo_dir/components/dormhub_audio/include" \
    -I"$mp3_repo_dir/components/dormhub_audio/third_party" \
    "$mp3_repo_dir/tests/runtime/mp3_eof_test.cpp" -o "$mp3_test_binary"
ASAN_OPTIONS=detect_leaks=1 "$mp3_test_binary" \
    "$mp3_repo_dir/tests/runtime/fixtures/mp3-eof/sine-48k.mp3"
