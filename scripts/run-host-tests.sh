#!/usr/bin/env bash
set -euo pipefail

test_binary=$(mktemp "${TMPDIR:-/tmp}/rlcd-domain-tests.XXXXXX")
trap 'rm -f "$test_binary"' EXIT

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror \
    -Icomponents/dormhub_domain/include tests/domain_logic_test.cpp \
    -o "$test_binary"
"$test_binary"
