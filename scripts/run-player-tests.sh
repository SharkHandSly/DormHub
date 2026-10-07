#!/usr/bin/env bash
set -euo pipefail
player_test_dir=$(mktemp -d "${TMPDIR:-/tmp}/rlcd-player-tests.XXXXXX")
trap 'rm -rf "$player_test_dir"' EXIT
"${CXX:-c++}" -std=c++17 -pthread -Wall -Wextra -Werror \
    -Itests/runtime/player_stubs -Itests/runtime/stubs \
    -Icomponents/dormhub_player/include -Icomponents/dormhub_audio/include \
    -Icomponents/dormhub_storage/include \
    tests/runtime/player_test.cpp -o "$player_test_dir/test"
"$player_test_dir/test"
"$player_test_dir/test" corrupt-mode
"$player_test_dir/test" allocation-failure
"$player_test_dir/test" task-failure
"$player_test_dir/test" scan-allocation-failure
"$player_test_dir/test" psram-fallback
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Icomponents/dormhub_audio/include tests/runtime/audio_transport_test.cpp \
    -o "$player_test_dir/transport"
"$player_test_dir/transport"
