# DormHub

DormHub 是面向 Waveshare ESP32-S3-RLCD-4.2 的完整离线优先宿舍桌面助手。固件使用 ESP-IDF 5.5.1、C++17 和 LVGL 9.4，覆盖课表、统一任务、闹钟、专注、环境趋势、宿舍工具、每日金句与高中古诗文、双语英语好句、资料阅读、本地音频、按键语音、本地 Web 管理、BLE、双分区 OTA、备份与故障恢复。

## 快速上手

1. 通过 USB 连接 Waveshare ESP32-S3-RLCD-4.2，按下文步骤刷写完整固件（含语音模型）。
2. 启动后在设备“设置”页查看热点名称和热点密码，连接热点并访问 `http://192.168.4.1`，管理页直接打开，无需再次登录。
3. 在 Web 管理页执行手机校时，设置学期起止日期，并按需导入课表、任务或闹钟。
4. 可选：将 UTF-8 TXT/Markdown 放到 SD 卡的 `assets/books`，将 WAV/MP3 放到 `assets/audio`。

当前代码版本为 **0.6.0**，尚未创建发布标签。改动见 [更新日志](CHANGELOG.md)；构建结果和固件下载见 [GitHub Actions](https://github.com/Chineseshuaji/DormHub/actions/workflows/firmware-ci.yml)，正式版本见 [Releases](https://github.com/Chineseshuaji/DormHub/releases)。以对应提交的构建结果为准，板级验证范围见 [状态记录](docs/STATUS.md)。

## 设备操作

设备界面固定为九页：首页、课表、任务、专注、环境、工具、每日、阅读、设置。

- 单击 KEY：切换页面；闹钟响铃时贪睡，课程或任务提醒时关闭提醒。
- 双击 KEY：执行当前页主操作；课表页从周一至周日全表进入本周实际课程详情并循环浏览（包含自定义时间课程）；任务页从当前作业启动专注，也可启停专注、创建快速闹钟或阅读翻页。
- 长按 KEY：返回首页；响铃时关闭闹钟。
- 按住 KEY 约 0.8 秒：开始离线按键语音，松开后识别。设备不会持续监听，也不会保存原始录音。

首页优先显示响铃、正在专注、正在上的课和两小时内下一课，18 点后预览明日首项课程及数量。关联作业专注结束后，设备和 Web 都询问是否完成：双击确认完成，单击表示稍后继续；任务也可在管理页或用语音完成。完整 CJK 字库用于用户导入的课程、任务和文档名称，避免中文显示为方框。

标题和提醒标题使用 24 px，正文使用 16 px，完整课表单元格使用 10 px。字库包含常用中文标点、破折号、省略号、温度和箭头等符号；生僻中文标题保持 24 px 字号，不再回退成小字。

## 数据与功能

- 课表：内置高一12班周一至周六课程及作息（默认周日无课），每日 11 节；周四第七节按教学周单双周切换音乐与美术。周表、首页和提醒共用实际日期解析，包含学期、周掩码、单双周、单课变更、两天课表互换及假期区间。当前课反白显示并提示下课倒计时；Web 提供完整今日、明日课程。自定义时间和周日课程可在本周逐门详情中查看。
- 任务：待办、作业、考试、日程统一模型，包含课程、截止、提醒、优先级和重复规则；Web 可编辑、完成和撤销，并提供今天、明天和本周视图。重复任务完成推进到下一次，撤销恢复上次截止时间及提醒状态；修改日期或重复规则后旧撤销记录失效。
- 闹钟：一次性、工作日、周末、每天、普通、午休、考试、渐强音量、贪睡和免打扰。
- 专注：25/5、50/10、自定义科目与时长、双击开始/暂停/继续、单击切页、放弃、完成轮次和 7 天统计。从作业启动会带入科目，结束后确认是否完成作业；稳定编号及截止日期快照防止勾错另一项或下一次重复任务。科目统计保存在设备，含放弃前已投入时间、排除暂停和休息，最多 11 个独立科目及“其他”汇总。
- 环境：SHTC3 温湿度、露点、舒适度、5 分钟采样、24 小时与 7 天趋势；SD 卡保存 CSV。启动时先唤醒传感器、软复位到确定状态并核对器件 ID；每次采样失败会重试，瞬时失败不会让“环境”页一直停在零值。
- 本地资料：读取 `/sdcard/assets/books` 中的 UTF-8 TXT/Markdown，按 UTF-8 边界分页并保存进度。
- 本地音频：播放 `/sdcard/assets/audio` 中的 16-bit PCM WAV 或 MP3。Web 页面提供完整播放器：正在播放面板、进度条拖动跳转、暂停/继续、上一首/下一首、列表循环与随机播放，曲目播放中按秒刷新，播放状态由 `GET /api/audio/status` 提供；设备端设置页同时显示曲名与播放进度。
- 宿舍工具：共享物品、费用、值日等定长离线事项模型。

## 本地管理

设备启动 SoftAP 后访问 `http://192.168.4.1`，不再要求管理页登录密码。首次启动生成的设备密码用于连接热点和签名 SD 升级包，可在“设置”页查看。管理页面和 API 只接受热点入口，并拒绝浏览器跨来源写入。页面全部嵌入固件，不使用 CDN；支持课程、任务、闹钟直接编辑，闹钟启停、自选星期及一次性日期，重复任务完成与撤销，学期与调停课设置、作业专注联动、音频、备份及手机校时。可选校园 Wi-Fi 使用 APSTA，用于内容更新和 NTP 对时，校园网侧不能访问管理页面。

课程导入支持 Excel 表格粘贴（TSV）和 UTF-8 CSV，先预览逐行错误，再选择追加或替换。容量为课程 96、任务 32、闹钟 16、单课变更 24、整日规则 16。日常保存只修改所选记录，不重置正在运行的专注、提醒标记或其他数据；完整 JSON 导入用于备份恢复，新格式保留关联任务、撤销记录、科目统计和整日规则，并兼容旧 JSON 格式。

“每日”页面采用联网更新、Flash 原子缓存、离线回退的三级策略：一言提供文学/哲学金句，今日诗词的客户端接口仅在返回标题命中高中篇目白名单时更新古诗文，ZenQuotes 提供英语每日句，MyMemory 生成中文翻译。中文金句会在后台分次获取并去重，一轮最多储备 30 条，余量不超过 7 条时联网补充；每天按设备本地日期取出一条，同一天重启保持原句。英语或翻译失败不会反复替换当天已选的中文金句，失败请求间隔 30 分钟重试。缓存耗尽或完全断网时，内置的 12 组金句和双语英语句也会按日期轮换。手动刷新会立即切换到下一条缓存金句，断网且缓存耗尽时切换内置金句；旧的后台响应不会覆盖刷新后的内容。免费 ZenQuotes 内容按其要求在 Web 页保留来源链接。

设备连接配置的 Wi-Fi 后，通过 `ntp.aliyun.com`、`ntp.tencent.com`、`pool.ntp.org` 自动对时，每小时再次同步，断线重连后重新发起同步。按北京时间（UTC+8）显示，对时结果回写外部 RTC，供断网重启恢复；RTC 写入失败会重试，运行中不再用旧 RTC 覆盖系统时间。首次未联网时仍使用 RTC / 编译时间。只连接设备热点、未配置可访问互联网的上游 Wi-Fi 时无法进行 NTP 对时。

专注或休息过程中重启，计时器会恢复为“已暂停”，保留最近保存的剩余时间、阶段和统计，手动继续后才会计时。专注投入每分钟保存检查点，暂停、放弃及阶段切换也会保存；突然断电可能丢失最近不足一分钟的投入进度。

温湿度传感器同样按“重启后重新确认”处理：冷启动、刷写或看门狗复位都可能打断一次转换，而数据手册规定转换期间传感器不回应任何 I²C 访问。固件因此在开机时等待转换结束后软复位传感器并核对 ID，采样失败时再重试，避免首次读数以 NACK 失败后环境页一直显示零值。

BLE 服务仅广播本地状态和接收固定编号命令，不传输隐私数据。控制特征要求 Secure Connections、MITM 认证和绑定，六位配对码显示在设备“设置”页。受 ESP32-S3 内部 DMA 内存限制，显示、ESP-SR、SoftAP 和 BLE 无法四者同时稳定运行：固件启动时按设置在 SoftAP 与 BLE 之间二选一，默认启用 SoftAP；修改设置后重启生效。BLE 模式下向控制特征写入单字节 `12` 会重新启用 SoftAP 并自动重启，避免失去管理入口。离线中文语音支持下一页、返回首页、开始/暂停/结束专注、创建/关闭闹钟、完成任务、静音/取消静音和备份数据。

## 存储、升级与可靠性

- NVS 数据带 schema、CRC 和旧版迁移；写入前校验所有数量、枚举、字符串及时间范围。
- 内置 FAT 与 SD 文件使用临时文件、同步和原子重命名；启动时恢复残留临时文件。
- SD 目录包括 `config`、`data`、`assets/books`、`assets/audio`、`backup` 和 `logs`。
- 16 MB Flash 使用两个 4 MB OTA 应用分区、3 MB ESP-SR 模型分区、内部存储和 coredump 分区。
- SD 离线升级同时要求 `/sdcard/update.bin` 和 `/sdcard/update.hmac`。HMAC 使用本机热点密码生成，固件还会拒绝相同版本与降级版本；健康启动后才确认新镜像，异常启动由 bootloader 回滚。
- 看门狗、崩溃转储、低电量保存、无 SD/RTC/传感器/音频的降级启动均已启用。

## 固定版本与完全离线构建

- ESP-IDF：5.5.1
- 目标：ESP32-S3-WROOM-1-N16R8（16 MB Flash / 8 MB PSRAM）
- C++：C++17，禁用 exceptions / RTTI
- LVGL：9.4.0
- ESP-SR：2.5.1，中文 MultiNet 7 模型

所有必需组件、模型和字体均已随仓库固定，可在没有网络的环境中 fullclean 后构建：

```bash
source /path/to/esp-idf-v5.5.1/export.sh
./scripts/check-offline-build.sh
idf.py -p /dev/ttyACM0 flash monitor
```

烧录命令会同时写入 bootloader、分区表、OTA 初始数据、主固件和 `srmodels.bin`。USB 完整烧录会重写 OTA 初始数据，不等同于保留旧应用的在线升级；SD OTA 使用非活动应用分区，并在健康启动后确认新镜像。

制作 SD 升级包时运行 `./scripts/sign-sd-update.sh build/dormhub.bin`，输入设备“设置”页中的热点密码，然后把生成的 `update.bin` 和 `update.hmac` 一起放到 SD 卡根目录。签名与设备密码绑定，不同设备使用不同密码时需要分别生成。

### 下载固件包并通过 USB 刷写

在成功的 Actions 运行页面下载 `RLCD-<提交 SHA>` artifact 并解压，包内包含 OTA 单文件、完整烧录压缩包、SHA-256 校验文件和大小报告。先在解压目录执行 `sha256sum -c RLCD-*-sha256.txt`，再解开 `RLCD-*-full-flash.tar.gz`，进入生成的完整烧录目录。

加载 ESP-IDF 5.5.1 环境后，在包含 `flash_args` 的目录执行：

```bash
python -m esptool --chip esp32s3 --port /dev/ttyACM0 --baud 460800 write_flash @flash_args
```

将串口路径替换为本机开发板端口。此命令按包内地址写入启动程序、分区表、OTA 初始数据、应用和语音模型，无需执行整片擦除。烧录后查看 115200 波特率启动日志，确认出现 `DormHub ready`，并检查是否存在崩溃、看门狗或外设初始化错误。串口日志验证不替代屏幕、按键和音频的实际操作测试。

### 本地检查

```bash
./scripts/run-host-tests.sh
./scripts/run-font-tests.sh
node --test tests/web/manage.test.cjs
bash -n scripts/*.sh
shellcheck scripts/*.sh
git diff --check
```

主机回归测试覆盖学期边界、按日期解析课程、整日互换和假期、任务提醒去重、重复完成撤销、关联专注与科目统计、schema 3/4→5 迁移，以及 SHTC3 时序和器件校验。管理页测试覆盖 CSV/TSV 校验、日期和重复规则、编辑保存及专注联动。加载 ESP-IDF 环境后可运行 `./scripts/run-management-tests.sh`，使用真实 cJSON 验证管理接口和备份恢复；`./scripts/run-daily-tests.sh` 验证每日缓存和联网重试，两者均已接入 CI 的完整构建脚本。`./scripts/run-time-tests.sh` 验证 NTP 对时和 RTC 写入重试。完整固件编译仍需 ESP-IDF 环境。

## 持续集成与发布

GitHub Actions 会在推送到 `main`、提交 Pull Request 或手动触发时，使用固定的 ESP-IDF 5.5.1 完整离线构建项目，检查 4 MB OTA 分区上限，并保留 14 天可下载的 OTA 与完整烧录包。

发布新版本时，先让 `CMakeLists.txt` 中的项目版本与标签一致，再推送形如 `v0.5.1` 的标签。发布工作流会重新干净构建，生成 OTA 固件、完整首次烧录包、SHA-256 校验文件和固件大小报告，并创建对应的 GitHub Release。

## 模块边界

- `board_support` / `board_display` / `ui_port`：共享 I²C、RTC、SHTC3、电池、KEY、SDMMC、RLCD 和 LVGL。
- `dormhub_domain` / `dormhub_academic`：持久化领域模型、教学周、单双周和课程例外计算。
- `dormhub_scheduler` / `dormhub_focus` / `dormhub_environment`：闹钟与提醒、专注状态机、环境采样及趋势。
- `dormhub_audio` / `dormhub_voice`：ES8311、ES7210、WAV/MP3 与按键离线识别。
- `dormhub_storage` / `dormhub_web` / `dormhub_ble` / `dormhub_ota`：文件、管理界面、BLE 和升级。
- `dormhub_core` / `dormhub_power` / `dormhub_ui`：静态事件总线、电源状态和九页中文 UI。
- `dormhub_daily`：每日 API 聚合、HTTPS 获取、篇目筛选、翻译和原子缓存。

板测记录见 [`docs/STATUS.md`](docs/STATUS.md)，上游来源见 [`docs/UPSTREAM.md`](docs/UPSTREAM.md)，第三方许可见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
