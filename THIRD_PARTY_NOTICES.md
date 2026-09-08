# Third-party notices

## Waveshare ESP32-S3-RLCD-4.2 example code

- Source: https://github.com/waveshareteam/ESP32-S3-RLCD-4.2
- Pinned commit: `eb1f63427d735a22b9c30e22fa63ebddae1834d3`
- Local paths: `components/board_display/`, `components/ui_port/`,
  `components/codec_board/`; hardware pin and protocol reference for
  `components/board_support/`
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
- Local paths: `components/dormhub_ui/fonts/dormhub_zh_10.c`,
  `components/dormhub_ui/fonts/dormhub_zh_16.c` and
  `components/dormhub_ui/fonts/dormhub_zh_24.c`
- DormHub change: the 10 px and 16 px faces contain the complete CJK ranges used for
  dynamic/imported content, and the 24 px face includes common Chinese titles with same-size fallback for rare CJK.

## DejaVu Sans symbols

- Local paths: `components/dormhub_ui/fonts/dormhub_zh_*.c`.
- License and copyright: [LICENSE-DejaVu.txt](components/dormhub_ui/fonts/LICENSE-DejaVu.txt).
- DormHub change: rasterized Latin supplements, punctuation and symbols at 10, 16 and 24 px.

## Espressif audio and offline speech components

- Components: `esp_codec_dev` 1.4.0, `esp-sr` 2.5.1, `esp-dsp` 1.8.0 and `dl_fft` 0.6.0.
- Sources: the Espressif Component Registry and their corresponding official GitHub projects.
- Local paths: `components/esp_codec_dev/`, `components/esp-sr/`,
  `components/espressif__esp-dsp/`, `components/espressif__dl_fft/`.
- Licenses: retained in each vendored component. The ESP-SR snapshot is trimmed to the
  ESP32-S3 libraries and selected Chinese MultiNet model needed by DormHub.

## dr_mp3

- Source: https://github.com/mackron/dr_libs/blob/master/dr_mp3.h
- Local path: `components/dormhub_audio/third_party/dr_mp3.h`
- License: dual public-domain or MIT-0 terms embedded in the source header.
