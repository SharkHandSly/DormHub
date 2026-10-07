#!/usr/bin/env bash
set -euo pipefail
audio_pipeline_repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
audio_pipeline_dir=${1:-"$audio_pipeline_repo/dist/audio-pipeline-tests"}
mkdir -p "$audio_pipeline_dir"
"${CXX:-c++}" -std=gnu++17 -O2 -pthread -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$audio_pipeline_repo/tests/runtime/audio_pipeline_stubs" \
    -I"$audio_pipeline_repo/components/dormhub_audio/include" \
    -I"$audio_pipeline_repo/components/dormhub_audio/third_party" \
    "$audio_pipeline_repo/tests/runtime/audio_pipeline_test.cpp" \
    -Wl,--wrap=fopen,--wrap=fread,--wrap=__fread_chk,--wrap=fclose,--wrap=ferror \
    -o "$audio_pipeline_dir/audio-pipeline-test"
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$audio_pipeline_dir/audio-pipeline-test" \
    "$audio_pipeline_repo/tests/runtime/fixtures/mp3-eof/sine-48k.mp3"
