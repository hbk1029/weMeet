# WeMeet - 视频会议系统

WeMeet 是一个面向 Windows 桌面端的自托管视频会议系统。客户端使用 C++/Qt 5，Linux 服务端负责账号、好友、会议信令和 SFU 媒体转发；当前源码覆盖双向音视频、屏幕共享、会议与私聊、主持人管理和本地录制。

当前实现使用私有二进制协议，不包含 Web、移动端或 WebRTC 客户端。媒体与信令严格分离：登录、会议控制、聊天和好友操作走 TCP，音频、视频和屏幕共享走 RTP/RTCP over UDP。

## 项目结构

```
WeMeetClient/         # 仓库根目录；Qt5 客户端（Windows）
├── kernel.*          # 客户端总控、协议分发、会议生命周期和重连
├── meeting_dialog.*  # 会议 UI 与音视频管线
├── audio/            # 音频采集、DSP、Opus、播放
├── video/            # 摄像头/屏幕采集、H.264、渲染
├── sync/             # AVSync 同步决策与呈现等待
├── recording/        # MediaRecorder 本地录制
├── network/          # TcpClient / UdpClient；rtp/ 打包、分流、Pacer、重传；rtcp/ 反馈
├── WeMeetServer/     # Linux C++ 服务端、数据库结构（MySQL + BCrypt）
└── third_party/      # 服务端可复现构建所需的固定版本源码依赖
```

## 功能特性

- 用户注册/登录、账号切换、好友与好友请求、在线状态、私聊
- 会议创建、加入、退出、结束、历史、文字聊天、踢人和禁言
- 48 kHz 单声道音频：SDL2 I/O、Opus 编解码、SpeexDSP AEC/AGC/NS
- OpenCV 采集、FFmpeg H.264、双层 Simulcast、OpenGL YUV 渲染
- 屏幕共享、RTCP 自适应、NACK/IDR 丢包恢复、Last-N 解码，以及基于音频播放时钟的音画同步；会议侧已传入真实视频 SSRC，同一发布者共享 `captureMs`，跨发布者绝对 RTCP/NTP 映射仍为部分接入
- AAC + H.264 本地 MP4 录制
- TCP 心跳、断线重连与会议状态恢复

## 技术栈

| 组件 | 技术 |
|------|------|
| 客户端 UI | Qt 5.15.2 Widgets + Designer |
| 客户端编译 | MinGW 8.1 32 位，C++14 |
| 服务端 | Ubuntu 22.04 + GCC，纯 C++11；qmake 只用于生成 Makefile |
| 网络 | `QTcpSocket` 信令 + `QUdpSocket` RTP/RTCP 媒体 |
| 数据库 | MySQL (`libmysqlclient`) + BCrypt |
| 音频 | SDL2 + Opus + SpeexDSP，48 kHz mono |
| 视频 | OpenCV 4.2.0 + FFmpeg 4.2.2 H.264 + OpenGL |

## 在另一台电脑获取代码

客户端和服务端属于同一个 Git 仓库，克隆一次即可获得两部分源码。在 Mac 的终端执行：

```bash
git clone https://github.com/hbk1029/weMeet.git
cd weMeet
git switch master
```

仓库根目录是客户端，`WeMeetServer/` 是服务端。继续开发前先读 `AGENTS.md`、`docs/STATUS.md` 和 `docs/PLAN.md`。以后同步更新可在工作树干净时执行 `git pull --ff-only`。

当前客户端只验证过 Windows / Qt 5.15.2 / MinGW 32 位，仍包含 Windows API 和 Windows 库链接；Mac 可以查看、修改源码，但尚不能直接按现有脚本原生编译运行。Windows 的 OpenCV、FFmpeg、Opus 等部分依赖库、可执行文件、运行时凭据和测试产物不随仓库迁移，不能把克隆完成等同于运行环境就绪。服务端构建脚本面向 Ubuntu；依赖与配置步骤见 `docs/BUILD.md`。macOS 原生客户端适配需要单独完成并验证。

## 快速开始

### 1. 配置

当前本地源码要求客户端可执行文件目录下的 `server.conf` 与服务端工作目录下的 `server.conf` 都包含三行；缺行或端口非法会直接失败：

```text
<SERVER_IP>
<TCP_PORT>
<UDP_PORT>
```

客户端实际读取 `QCoreApplication::applicationDirPath()/server.conf`。三环境模板位于 `config/dev|staging|prod/`，构建和启动脚本会把所选客户端模板复制到产物目录。`dev` 指向本地 VM；`staging` 是当前上海云端验证环境，客户端使用公网 IP `122.152.221.93`，服务端绑定私网 IP `172.17.0.9`；`prod` 仍是文档保留地址。服务端数据库凭据来自环境变量，或工作目录中权限为 `0600` 的 `server.env`；模板见 `WeMeetServer/server.env.example`。

### 2. 客户端

当前机器已核验的工具链是：

- `D:\SDKs\Qt\5.15.2\mingw81_32\`
- `D:\SDKs\Qt\Tools\mingw810_32\`

推荐在 PowerShell 中运行；脚本路径相对仓库根目录，默认工具链可由 `WEMEET_QT_ROOT`、`WEMEET_MINGW_ROOT` 覆盖：

```powershell
.\scripts\build-client.ps1 -Configuration Release -Profile dev -Clean
.\scripts\build-client.ps1 -Configuration Debug -Profile dev -Clean
```

Git Bash 可用 `./build.sh Release dev`。修改任何 `.h` 后必须重新运行 qmake；脚本会自动执行。产物支持 `--version` 查看版本、Commit、构建时间和协议版本。完整说明见 `docs/BUILD.md`。

### 3. 服务端

本地 `WeMeetServer/` 是服务端源码权威来源。Ubuntu 上使用统一脚本安装依赖并构建：

```bash
bash scripts/install-server-deps.sh
bash scripts/build-server.sh Release dev
```

脚本输出到 `dist/server-release`，并始终从 `WeMeetServer.pro` 重新生成 Makefile。服务端依赖 `pthread`、`libmysqlclient`、固定提交的 `libbcrypt` 和 `crypt`；固定 BCrypt 源码随仓库位于 `third_party/libbcrypt/`，安装脚本无需从 GitHub 下载。数据库结构由 `WeMeetServer/schema.sql` 创建，不包含账号或业务数据；连接凭据只由部署环境或 0600 的 `server.env` 管理。

远端目录不是源码基线，本地 `WeMeetServer/` 始终是服务端权威来源。2026-10-03 已在全新的腾讯云 Ubuntu 22.04 实例上仅按仓库脚本完成依赖安装、Debug/Release 构建、建库和 systemd 启动；公网 TCP、UDP 探测及双账号信令冒烟通过。该实例仍是受控 `staging` 验证环境，尚未完成跨网络媒体与 30 分钟长稳验收。精确状态见 `docs/STATUS.md`。

## 协议

自定义二进制协议基于 `_DEF_PROTOCOL_BASE=1000`。客户端定义在 `network/def.h`，服务端定义在 `WeMeetServer/Net/def.h`；共享协议号、结构体字段顺序和大小必须同步修改。两端 `_DEF_PROTOCOL_COUNT` 当前均为 44。

## 测试

手工回归入口是 `TEST_CHECKLIST.md`，当前有 90 个检查项，完整媒体验证需要至少两个客户端实例。

TCP 信令冒烟入口是 `test/smoke_test.py`，默认只测试当前服务。`--build --restart` 会先执行 qmake clean build，并要求显式设置 `WEMEET_SERVER_RESTART_CMD`。地址、端口、VM 用户和目录均可通过 `WEMEET_*` 环境变量覆盖。Python 的五 SSRC 会议布局已有单元测试。

统一自动回归入口是 `test/run_regression.ps1`：`Fast` 覆盖媒体分析单测、协议、RTP/RTCP、生产 AudioDsp/SpeexDSP AEC 门禁和 TCP 业务，`Media -Mode Hardware` 验证真实设备，`Media -Mode Synthetic` 用 `standard-media/v1` 确定性 PCM/QImage 验证相同的 Opus、H.264、RTP 和录制链路；非重连短基线还会自动检查三路 sender/receiver dump、音频 RMS/Peak/削波/静音/SNR/卡顿、视频 PSNR/SSIM/黑帧/重复/冻结，以及静音零包窗口与恢复时延。`rtc_baseline_10m`、`rtc_soak_30m` 和 `rtc_soak_60m` 进一步输出逐 SSRC QoS、首帧、卡顿、资源、JSON/CSV/离线 HTML、Bad Case 和带产物哈希的 manifest。媒体测试构建由 `FEATURE_TEST_AUTOMATION` 隔离，并启用测试事件、QoS 与质量采样宏；凭据只从 `WEMEET_TEST_ACCOUNT_*` / `WEMEET_TEST_PASSWORD_*` 环境变量读取，未采集指标保持 `null + missing`。服务端可用 `bash scripts/build-server.sh Release dev RtcTelemetry` 生成隔离的遥测候选产物。命令和退出码见 `docs/BUILD.md`；标准素材与离线分析入口见 `test/fixtures/README.md`。当前结果与证据入口见 `docs/STATUS.md`。

压力、弱网和质量工具位于 `test/`，具体适用场景见 `docs/ARCHITECTURE.md` 的验证导航。

RTC 测试体系的指标、事件、缺失值和初始准出阈值见 `docs/rtc-metrics-definition.md`；分阶段实施顺序、产物契约和回滚边界见 `docs/rtc-test-plan.md`。RTC-T0～T6、T7 的可控 UDP 注入与清理、T8a 无界面传输客户端、T9a 报告、60 分钟双客户端媒体长稳、20 次 systemd 进程/监听恢复和在房传输级重启恢复已经落地；8 用户 staging 60 分钟传输长稳已形成有效 FAIL。当前候选已增加 SFU 接收/逐订阅端转发窗口与 runner 资源/socket 证据，用于隔离公网/SFU/runner 接收瓶颈；它仍需在恢复后的 dev VM 重新 qmake、编译并短场景实测，不能提前写成根因已确定。跨机器精确 E2E、原生编解码 Headless、完整弱网准出、60 分钟原生 codec 多人和原生媒体跨服务重启恢复仍未完成，不能用现有同机结果代替 P1。

## 项目文档

- `AGENTS.md`：项目硬约束、阅读路径和验证规则
- `docs/ARCHITECTURE.md`：当前代码地图、关键数据流和修改导航
- `docs/DECISIONS.md`：已采纳的重要技术选择及原因
- `docs/BUILD.md`：配置档、构建脚本、依赖版本和固定容量清单
- `docs/STATUS.md`：当前快照、风险、阻塞和最近验证
- `docs/PLAN.md`：后续事项、优先级和完成条件
- `docs/rtc-metrics-definition.md`：RTC 事件、指标公式、聚合语义与初始准出门槛
- `docs/rtc-test-plan.md`：RTC 测试体系的阶段、产物、验证与回滚计划
- `docs/superpowers/specs/` 与 `docs/superpowers/plans/`：历史设计和实施资料；是否已经落地需以当前代码与 Git 历史为准
- `TEST_CHECKLIST.md`：双客户端手工回归清单

## License

MIT
