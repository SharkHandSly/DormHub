# DormHub bitmap font notices

The `dormhub_zh_10.c`, `dormhub_zh_16.c` and `dormhub_zh_24.c` bitmap fonts combine:

- Google's Droid Sans Fallback (Copyright 2006–2010 Google Corp.), licensed under
  Apache License 2.0; see [`../../board_display/LICENSE`](../../board_display/LICENSE).
- DejaVu Sans Latin letters and symbols (Copyright 2003 Bitstream, Inc.; DejaVu
  changes are public domain); see [LICENSE-DejaVu.txt](LICENSE-DejaVu.txt).

The 10 px and 16 px faces include the source font's CJK ranges. The 24 px face
contains GB2312 Chinese characters and characters in application source, plus
punctuation and symbols. For other CJK supported by the 16 px face,
`title_fallback.c` enlarges the bitmap and metrics to a 24 px em. It never returns
an unscaled 16 px glyph for a title. This keeps the existing 4 MiB OTA layout;
uncommon characters enlarged from 16 px can look less smooth than native 24 px.

Regenerate with `scripts/generate-ui-fonts.sh` (lv_font_conv 1.5.3) and run
`scripts/run-font-tests.sh` to validate actual LVGL glyph resolution and raster
output, including application string punctuation and imported CJK at title size.
