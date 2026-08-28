# Third-party notices

## Waveshare ESP32-S3-RLCD-4.2 example code

- Source: https://github.com/waveshareteam/ESP32-S3-RLCD-4.2
- Pinned commit: `eb1f63427d735a22b9c30e22fa63ebddae1834d3`
- Local paths: `components/board_display/`, `components/ui_port/`; hardware pin and
  protocol reference for `components/board_support/`
- License: Apache License 2.0; license copies are kept in both component directories.
- DormHub changes: component boundaries, bounded pixel access, synchronous DMA completion,
  error propagation, and ownership of display/LVGL resources.

## LVGL

- Source: https://github.com/lvgl/lvgl
- Version: `v9.4.0`
- Pinned commit: `c016f72d4c125098287be5e83c0f1abed4706ee5`
- Local path: `components/lvgl/`
- License: MIT; the upstream `LICENCE.txt` and `COPYRIGHTS.md` are retained.
- DormHub packaging change: examples, demos and tests are omitted from the vendored offline
  snapshot, and their include directories are removed from the ESP-IDF CMake adapter.

## Droid Sans Fallback UI glyphs

- Source: Android Open Source Project `DroidSansFallbackFull.ttf`
- Copyright: 2006–2010 Google Corp.
- License: Apache License 2.0
- Local paths: `components/dormhub_ui/fonts/dormhub_zh_16.c` and
  `components/dormhub_ui/fonts/dormhub_zh_24.c`
- DormHub change: generated 1-bit subsets containing ASCII and only the Simplified Chinese
  characters used by the Phase 1 interface.
