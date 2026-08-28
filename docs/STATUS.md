# DormHub 当前状态

## 当前架构

- `main/`：仅负责组合模块与消费事件，不直接访问硬件。
- `components/dormhub_core/`：静态内存事件总线及稳定事件类型。
- `components/dormhub_system/`：非可选平台启动、NVS 和启动诊断。
- `components/board_display/`：Waveshare RLCD SPI 驱动的受控本地快照。
- `components/ui_port/`：显示对象、LVGL tick/task/mutex 与单色刷新桥。
- `components/dormhub_ui/`：只依赖 UI 端口的 DormHub 页面。
- RTC、传感器、存储、按键、调度等模块尚未接入。

## 已完成的硬件驱动

- ST7305/ST7306 系列 400×300 RLCD 驱动已接入并通过编译、链接验证。
- 使用官方引脚基线：MOSI 12、SCLK 11、DC 5、CS 40、RST 41。
- 增加像素边界检查和 SPI DMA 完成同步，避免覆盖仍在传输的帧缓冲。

以上均未完成实体开发板验证，不能据此宣称屏幕已点亮或刷新时序已通过。

## 已完成功能

- ESP-IDF 5.5.1 / ESP32-S3 / C++17 工程基线。
- 16 MB Flash、8 MB Octal PSRAM 默认配置。
- 双 OTA 分区和本地 FAT 数据分区。
- 禁用 C++ exceptions 与 RTTI。
- 启用任务看门狗。
- 不使用堆内存的 FreeRTOS Queue 事件总线。
- NVS 保守初始化；失败时不会自动擦除重要数据。
- 启动信息和复位原因日志。
- 锁定并随仓库保存 LVGL `9.4.0` 精简源码快照。
- 400×300 RGB565 双缓冲位于 PSRAM，由刷新桥转换为 RLCD 单色帧缓冲。
- 静态 DormHub 启动诊断页，显示 DISPLAY / EVENT BUS 在线状态和下一阶段模块。

## 当前问题

- 尚未进行实机烧录和显示验证；方向、全刷耗时、残影与停止刷新保持行为未知。
- RTC、SHTC3、电池、按键、SD 和音频均未集成。
- 当前 LVGL 使用完整 `src/` 快照并依赖链接器移除未启用功能；后续可继续缩短首次构建时间。

## 构建验证

2026-08-28 在 Linux ARM64 主机上完成：

- ESP-IDF `v5.5.1`
- `idf.py fullclean`
- 禁用组件管理器并将 HTTP/HTTPS 代理指向不可用本地端口后 `idf.py build`
- 自有 C++ 编译单元最终参数为 `-std=gnu++17 -fno-exceptions -fno-rtti`
- 构建日志中没有 `warning:` 或 `error:`
- `dormhub.bin` 为 593,808 bytes，3 MiB OTA 槽剩余 81%

这证明 Phase 0B 不需要联网下载项目依赖；尚未证明任何实机硬件行为。

## 本阶段边界

本阶段只交付可编译的显示基础和静态诊断 UI，不伪造传感器数据，也不把编译
成功描述成屏幕已实机点亮。

## 下一最小阶段建议

将固件烧录到 Waveshare ESP32-S3-RLCD-4.2，验证 400×300 横屏方向、启动页布局、
全刷耗时和停止刷新后的保持行为。显示验收通过后，再以独立组件接入
PCF85063A RTC 与 SHTC3，并通过事件总线发布真实状态。
