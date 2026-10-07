#!/usr/bin/env bash
set -euo pipefail
pcm_repo_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
pcm_test_dir=${1:-"$pcm_repo_dir/dist/pcm-tests"}
mkdir -p "$pcm_test_dir"
"${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$pcm_repo_dir/components/dormhub_audio/include" \
    "$pcm_repo_dir/tests/runtime/pcm_ring_test.cpp" -o "$pcm_test_dir/pcm-ring-test"
ASAN_OPTIONS=detect_leaks=1 "$pcm_test_dir/pcm-ring-test"
