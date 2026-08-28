# DormHub

面向 Waveshare ESP32-S3-RLCD-4.2 的离线优先宿舍桌面助手。

当前里程碑是 **Phase 0A：可编译的系统骨架**。项目尚未宣称完成任何板级
驱动；实时进度见 [`docs/STATUS.md`](docs/STATUS.md)，官方基线见
[`docs/UPSTREAM.md`](docs/UPSTREAM.md)。

## 固定版本

- ESP-IDF：`v5.5.1`
- C++：C++17，禁用 exceptions / RTTI
- 目标：ESP32-S3-WROOM-1-N16R8
- LVGL：计划锁定 `9.4.0`，尚未在 Phase 0A 引入

## 构建

首次安装 ESP-IDF 工具环境后：

```bash
source /path/to/esp-idf-v5.5.1/export.sh
idf.py fullclean
idf.py build
```

最终要求是在依赖已入库或进入本地缓存后断网执行以上命令。构建目录、生成的
`sdkconfig` 和组件管理器输出不提交到 Git。

当前 Phase 0A 没有第三方组件，可执行重复验证脚本：

```bash
source /path/to/esp-idf-v5.5.1/export.sh
./scripts/check-offline-build.sh
```

## 设计约束

- UI 不直接访问硬件。
- 硬件模块通过固定大小事件发布状态。
- 核心功能不依赖网络。
- NVS 初始化失败不会自动擦除闹钟和设置。
- 板级驱动优先复用并注明 Waveshare 官方实现来源。

