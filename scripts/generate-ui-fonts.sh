#!/usr/bin/env bash
set -euo pipefail

font_source="${1:-/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf}"
if [[ ! -f "$font_source" ]]; then
    echo "Chinese source font not found: $font_source" >&2
    exit 1
fi

latin_source="${2:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}"
if [[ ! -f "$latin_source" ]]; then
    echo "Latin/symbol source font not found: $latin_source" >&2
    exit 1
fi

# GB2312 covers common Chinese titles. Rare imported characters use the 24 px
# adapter over the complete 16 px face, keeping both OTA slots within 4 MiB.
title_symbols=$(python3 - <<'PYCHAR'
from pathlib import Path
chars = set()
for high in range(0xB0, 0xF8):
    for low in range(0xA1, 0xFF):
        try:
            chars.update(bytes([high, low]).decode("gb2312"))
        except UnicodeDecodeError:
            pass
for path in Path("components").glob("dormhub_*/*.cpp"):
    chars.update(c for c in path.read_text() if '\u3000' <= c <= '\uffef')
print(''.join(sorted(chars)))
PYCHAR
)
for size in 10 16 24; do
    charset=(--range "0x20-0x7E,0x3000-0x303F,0x3400-0x4DBF,0x4E00-0x9FFF,0xFF00-0xFFEF")
    fallback=(--lv-fallback "lv_font_montserrat_${size}")
    if [[ "$size" == 24 ]]; then
        charset=(--symbols "$title_symbols" --range "0x20-0x7E,0x3000-0x303F,0xFF00-0xFFEF")
        fallback=(--lv-fallback dormhub_zh_24_fallback)
    fi
    npx --yes lv_font_conv@1.5.3 \
        --size "$size" --bpp 1 --format lvgl --no-kerning \
        --font "$font_source" "${charset[@]}" \
        --font "$latin_source" --range "0xA0-0x17F,0x2000-0x2027,0x2030-0x205E" \
        --symbols '℃℉←↑→↓↔↕±×÷≠≤≥∞√✓✔✕✖★☆●○■□△▲▼▽' \
        "${fallback[@]}" \
        --lv-include lvgl.h --lv-font-name "dormhub_zh_${size}" \
        --output "components/dormhub_ui/fonts/dormhub_zh_${size}.c"
    # lv_font_conv appends extra blank lines; keep generated sources Git-clean.
    perl -0pi -e 's/\n+\z/\n/' "components/dormhub_ui/fonts/dormhub_zh_${size}.c"
done
