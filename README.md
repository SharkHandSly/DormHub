# DormHub

面向 Waveshare ESP32-S3-RLCD-4.2 的离线优先宿舍桌面助手。

当前里程碑是 **Phase 0B：显示与 UI 基础**。官方 RLCD 显示桥和 LVGL 已接入并
通过离线编译，但尚未在实体开发板上验证；实时进度见 [`docs/STATUS.md`](docs/STATUS.md)，官方基线见
[`docs/UPSTREAM.md`](docs/UPSTREAM.md)。

## 固定版本

- ESP-IDF：`v5.5.1`
- C++：C++17，禁用 exceptions / RTTI
- 目标：ESP32-S3-WROOM-1-N16R8
- LVGL：`9.4.0`（源码快照随仓库保存）

## 构建

首次安装 ESP-IDF 工具环境后：

```bash
source /path/to/esp-idf-v5.5.1/export.sh
idf.py fullclean
idf.py build
```

最终要求是在依赖已入库或进入本地缓存后断网执行以上命令。构建目录、生成的
`sdkconfig` 和组件管理器输出不提交到 Git。

可执行重复离线验证脚本：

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

第三方来源和许可证见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
