#!/usr/bin/env bash
set -euo pipefail

test_binary=$(mktemp "${TMPDIR:-/tmp}/rlcd-domain-tests.XXXXXX")
test_storage=$(mktemp -d "${TMPDIR:-/tmp}/rlcd-runtime-tests.XXXXXX")
trap 'rm -f "$test_binary"; rm -rf "$test_storage"' EXIT

# domain_logic_test now also pins the consolidated range checks from model.hpp,
# which pulls in esp_err.h and the FreeRTOS headers, so it needs the stubs.
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/dormhub_domain/include \
    tests/domain_logic_test.cpp \
    -o "$test_binary"
"$test_binary"

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/dormhub_domain/include \
    -Icomponents/dormhub_daily/include \
    tests/runtime/focus_test.cpp tests/runtime/storage_io.cpp \
    components/dormhub_domain/model.cpp \
    -Wl,--wrap=fopen,--wrap=unlink,--wrap=rename -o "$test_binary"
RLCD_TEST_STORAGE="$test_storage" "$test_binary"

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Itests/runtime/stubs -Icomponents/dormhub_domain/include \
    -Icomponents/dormhub_daily/include -Icomponents/dormhub_academic/include \
    -Icomponents/dormhub_ui/include \
    tests/runtime/academic_test.cpp tests/runtime/storage_io.cpp \
    components/dormhub_domain/model.cpp components/dormhub_academic/academic.cpp \
    -Wl,--wrap=fopen,--wrap=unlink,--wrap=rename -o "$test_binary"
RLCD_TEST_STORAGE="$test_storage" "$test_binary"

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Icomponents/dormhub_audio/include \
    tests/runtime/audio_transport_test.cpp -o "$test_binary"
"$test_binary"

bash scripts/run-mp3-eof-tests.sh
bash scripts/run-pcm-tests.sh
bash scripts/run-audio-pipeline-tests.sh
bash scripts/run-display-tests.sh

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Imain tests/runtime/player_navigation_test.cpp -o "$test_binary"
"$test_binary"

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Icomponents/board_support/include \
    tests/runtime/shtc3_test.cpp components/board_support/shtc3.cpp \
    -o "$test_binary"
"$test_binary"
