# Droid Sans Fallback font notice

`dormhub_zh_10.c`, `dormhub_zh_16.c` and `dormhub_zh_24.c` contain bitmap glyphs generated from
Google's Droid Sans Fallback font (Copyright 2006–2010 Google Corp.).

The source font and these generated glyph data are distributed under the
Apache License 2.0. A complete license copy is retained at
[`../../board_display/LICENSE`](../../board_display/LICENSE).

The 10 px and 16 px faces contain complete CJK ranges for dynamic content;
the 24 px face contains the Chinese characters used by the fixed interface.
Recreate them with
`scripts/generate-ui-fonts.sh`.
