# DormHub

面向 Waveshare ESP32-S3-RLCD-4.2 的离线优先宿舍桌面助手。当前固件已到
**Phase 1**：实体板可显示时间、温湿度、电量、课表、任务、快速闹钟和番茄钟。
界面使用简体中文，并内置离线精简中文字库。

## 使用

设备只有一个 `KEY` 也能完成 Phase 1 操作：

- 单击：切换 Home / Timetable / Tasks / Alarm / Pomodoro 页面。
- 双击：执行页面主操作（浏览下一门课、完成任务、创建/取消一分钟快速闹钟、
  启停番茄钟、关闭响铃提示）。
- 长按：返回首页；在番茄钟页会同时停止本轮计时。

主功能完全离线。RTC、课程、任务、闹钟和番茄钟状态使用带版本及 CRC 的 NVS
结构保存；没有 SD 卡时会显示降级状态并继续启动。

## 固定版本与构建

- ESP-IDF：`v5.5.1`
- C++：C++17，禁用 exceptions / RTTI
- 目标：ESP32-S3-WROOM-1-N16R8（16 MB Flash / 8 MB PSRAM）
- LVGL：`9.4.0`（源码快照随仓库保存）

```bash
source /path/to/esp-idf-v5.5.1/export.sh
./scripts/check-offline-build.sh
idf.py -p /dev/ttyACM0 flash monitor
```

离线脚本会清理构建目录，并在禁用 ESP-IDF 组件管理器的情况下重新构建。生成的
`build/` 和 `sdkconfig` 不提交到 Git。

## 模块边界

- `board_support`：共用 I²C、PCF85063 RTC、SHTC3、电池 ADC、KEY 和 SDMMC。
- `dormhub_domain`：定长课表/任务/闹钟/番茄钟模型与 NVS 持久化。
- `dormhub_core`：静态 FreeRTOS 事件队列。
- `dormhub_ui`：只消费应用快照，不直接访问硬件。
- `board_display` / `ui_port`：RLCD、LVGL 生命周期与线程锁。

板测状态见 [`docs/STATUS.md`](docs/STATUS.md)，上游来源见
[`docs/UPSTREAM.md`](docs/UPSTREAM.md)，第三方许可见
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
