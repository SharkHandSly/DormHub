# 上游基线

DormHub 的板级实现以 Waveshare 官方仓库为依据，不从零重写已验证驱动：

- 仓库：`waveshareteam/ESP32-S3-RLCD-4.2`
- 已审阅提交：`eb1f63427d735a22b9c30e22fa63ebddae1834d3`
- 官方 ESP-IDF 示例目录：`02_Example/ESP-IDF`
- 首选显示基线：`09_LVGL_V9_Test`
- 已确认硬件：ESP32-S3、16 MB Flash、8 MB Octal PSRAM、ST7305/ST7306
  系列 400×300 RLCD、PCF85063A RTC、SHTC3、SDMMC、GPIO18 KEY。

## 已锁定源码

- Waveshare 显示与 LVGL 端口基线：上游提交
  `eb1f63427d735a22b9c30e22fa63ebddae1834d3`，Apache-2.0。
- LVGL：`v9.4.0`，提交 `c016f72d4c125098287be5e83c0f1abed4706ee5`，MIT。
- `components/board_display/` 和 `components/ui_port/` 保留派生来源与许可证；本地
  修改包括像素边界保护、DMA 完成同步、错误返回和 DormHub 生命周期封装。
- `components/lvgl/` 保存构建所需的源码、头文件、Kconfig、CMake 支持和许可证；
  examples、demos、tests 未纳入离线快照，相应 include 路径已从 ESP-IDF 适配文件移除。

板级驱动导入时必须：

1. 保留原许可证与来源说明。
2. 记录上游 commit 和本地修改。
3. 将依赖源码纳入仓库或离线组件缓存。
4. 先用对应官方独立示例验证硬件，再接入 DormHub 事件总线。
