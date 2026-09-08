#!/usr/bin/env bash
set -euo pipefail

font_test_dir="${1:-/tmp/rlcd-font-tests}"
cmake -S tests/fonts -B "$font_test_dir"
cmake --build "$font_test_dir" -j "${FONT_TEST_JOBS:-4}"
python3 - "$font_test_dir/corpus.txt" <<'PY'
from pathlib import Path
import re
import sys

chars = set()
# Ignore comments, but inspect every actual C/C++ string in application modules.
pattern = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:[^"\\]|\\.)*"', re.S)
for path in Path('components').glob('dormhub_*/*.cpp'):
    for match in pattern.finditer(path.read_text()):
        if match[0].startswith('"'):
            chars.update(ord(c) for c in match[0] if ord(c) >= 32)
Path(sys.argv[1]).write_text(''.join(f'{cp:x}\n' for cp in sorted(chars)))
PY
"$font_test_dir/font_test" "$font_test_dir/corpus.txt" "$font_test_dir/font-preview.pgm"
"$font_test_dir/ui_preview" "$font_test_dir"
