# DormHub 当前状态

## 当前架构

- `main/`：仅负责组合模块与消费事件，不直接访问硬件。
- `components/dormhub_core/`：静态内存事件总线及稳定事件类型。
- `components/dormhub_system/`：非可选平台启动、NVS 和启动诊断。
- `components/board/`、`ui/`、`scheduler/` 等模块尚未接入。

## 已完成的硬件驱动

尚无。仓库此前为空，不能把官方示例存在视为 DormHub 已集成或已在实机验证。

## 已完成功能

- ESP-IDF 5.5.1 / ESP32-S3 / C++17 工程基线。
- 16 MB Flash、8 MB Octal PSRAM 默认配置。
- 双 OTA 分区和本地 FAT 数据分区。
- 禁用 C++ exceptions 与 RTTI。
- 启用任务看门狗。
- 不使用堆内存的 FreeRTOS Queue 事件总线。
- NVS 保守初始化；失败时不会自动擦除重要数据。
- 启动信息和复位原因日志。

## 当前问题

- 显示、RTC、SHTC3、电池、按键、SD 和音频均未集成。
- 尚未进行实机烧录和硬件验证。
- LVGL 与 ST7305/ST7306 驱动尚未锁定到可离线构建的源码快照。

## 构建验证

2026-08-28 在 Linux ARM64 主机上完成：

- ESP-IDF `v5.5.1`
- `idf.py fullclean`
- 禁用组件管理器并将 HTTP/HTTPS 代理指向不可用本地端口后 `idf.py build`
- 自有 C++ 编译单元最终参数为 `-std=gnu++17 -fno-exceptions -fno-rtti`
- 构建日志中没有 `warning:` 或 `error:`
- `dormhub.bin` 为 232,928 bytes，3 MiB OTA 槽剩余 93%

这证明 Phase 0A 不需要联网下载项目依赖；尚未证明任何实机硬件行为。

## 本阶段边界

本阶段只交付可编译的启动骨架和事件边界，不伪造传感器数据或 UI。

## 下一最小阶段建议

导入并锁定 Waveshare 官方 `09_LVGL_V9_Test` 的显示驱动与 LVGL 9.4.0，
显示一个静态 DormHub 启动诊断页；验证 400×300 横竖屏方向、全刷耗时和停止
刷新后的实际显示行为。
