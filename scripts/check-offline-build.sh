#!/usr/bin/env bash
set -euo pipefail

if ! command -v idf.py >/dev/null 2>&1; then
    echo "idf.py is not available; source ESP-IDF v5.5.1 export.sh first." >&2
    exit 1
fi

if [[ "$(idf.py --version)" != "ESP-IDF v5.5.1" ]]; then
    echo "DormHub requires ESP-IDF v5.5.1." >&2
    exit 1
fi

./scripts/run-daily-tests.sh
./scripts/run-management-tests.sh

idf.py fullclean

# All production dependencies and speech models are vendored. Disabling the manager makes an
# accidental network dependency fail instead of being silently fetched.
IDF_COMPONENT_MANAGER=0 idf.py build
