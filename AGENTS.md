# WeMeet 开发与架构指南

本文档描述 WeMeet 当前仓库的真实架构、约束边界与本地联调方式，作为日常开发与 AI 协作的权威入口。

## 当前状态

- **运行形态**：单一仓库管理两端代码；客户端运行于 **macOS (`arm64`) + Qt 5.15.19**，服务端运行于 **OrbStack `ubuntu22` (Ubuntu 22.04 `arm64`)**，两端通过 OrbStack 自动目录共享共用同一份源码树。
- **当前进度**：
  - 双端 CMake 0 警告构建跑通，macOS 构建后自动将 `server.conf` 放入 `Contents/Resources/` 并使用本机证书签名；自动化测试已固化至 `tests/`（macOS C++ 单测 9/9 套件 35 用例、Ubuntu 服务端 C++ 单测 3/3 套件 9 用例、Protocol v3 双端回归 13/13 全部通过）；
  - **协议层已完成**：`common/protocol.h` 升级至 `ProtocolVersion = 3`（37 个协议按业务域分段 `1001~1399`），移除请求包内由服务端连接态决定的 `userId`/`userName`/`senderId` 及历史 `udpPort`；
  - **客户端已完成**：
    - 控制层按域拆分为 `Kernel`（连接/认证/协议分发）+ `FriendManager`（好友/私聊）+ `MeetingManager`（会议控制/媒体通道/SSRC/心跳）；
    - `MediaSession` 从 `MeetingDialog` 彻底抽离，并进一步将 `MeetingDialog` 拆出 `MeetingVideoView`（固定屏幕共享区含空态提示 + 参会人入会占位/视频双态卡片列）与 `MeetingMemberList`（统一成员条目与主持人菜单）；`Syncer` 精简为远端摄像头无缓冲决策器，`Renderer` 拆出独立 `shaders/video.{vert,frag}`（`.qrc` 内嵌），`MediaRecorder` 独立子线程排版混流；
    - 音频管线全面重构：新增纯 C++ 自适应 `AudioJitterBuffer`（每人独立有序缓冲、RFC 3550 滚动平均 + 迟到/PLC 快升 + 稳播 100 帧慢降并温和消化积压、40~160ms 动态伸缩、65535 序号回绕、Opus PLC 60ms 补帧与闭麦时钟清零、超 15 帧丢旧包），`AudioPlayback` 升级为 SDL 播放回调多人实时混音（单人直出、多人 `tanh` 软限幅）与 `SDL_LockAudioDevice` 停机同步，`AudioDecoder` / `AudioDsp` 去除多余 `QObject` 并重构 `ReferenceQueue` 环形队列；
    - 网络层完成 `RtcpManager` 梳理，RTP 层定名为 `RtpSession` / `RtpPacketer` / `RtpPacer` / `RtpNack`；
  - **服务端已完成**：
    - 控制层按域拆分为 `Kernel`（连接态 `fd ↔ userId` 鉴权分发与心跳）+ `OnlineUsers` + `PasswordHasher`（基于 `libsodium` Argon2id，移除历史内嵌 C 版 BCrypt）+ `UserService`（账号/好友/私聊，补齐注册格式与错误码校验）+ `MeetingService`（房间/会控/重连恢复）；
    - `MySQL` 线程安全与 `utf8mb4` 字符集加固、`ThreadPool` 固定线程池与 `std::function` 重构、`TCPServer` RAII `TcpConnection` / `SO_KEEPALIVE` / 连接数上限与空闲连接淘汰、`UDPServer` 纯 SSRC 动态 NAT 学习 + `QualityControl` 选层拆分及全服务端 `m_p*` 清理；
  - **分支状态**：均已合并并同步至 `origin/master`。

## 硬性约定

1. **信令与媒体严格分离**：
   - 登录、好友、聊天、会议控制、IDR/NACK/订阅请求走 **TCP**；
   - 音频、摄像头、屏幕共享走自研 **RTP/RTCP over UDP**；媒体发送失败时丢帧，严禁回退 TCP。
2. **协议唯一真相**：
   - `common/protocol.h` 是客户端与服务端唯一共享协议文件（`ProtocolVersion = 3`，`_DEF_PROTOCOL_COUNT = 37`，协议号按业务域分为 `1001~1099` 账号、`1101~1199` 好友私聊、`1201~1299` 会议、`1301~1399` 媒体控制）。
   - 修改协议结构必须保持两端二进制布局一致，并同步核对文件底部的 `static_assert`。
3. **单向分层依赖**：
   - 客户端：`client/ui` → `client/control` → `client/media` / `client/network` → `common`
   - 服务端：`server/control` → `server/net` / `server/mysql` / `server/thread_pool` → `common`
4. **命名与代码规范**：
   - **目录与文件**：仓库目录名为 `WeMeet`；所有内部目录与源码文件统一使用小写加下划线（`snake_case`）。仅构建与工具约定文件名保留标准大小写：`CMakeLists.txt`、`README.md`、`AGENTS.md`、`Info.plist.in`。
   - **类型与常量**：类、结构体、枚举类型用大驼峰（`PascalCase`，如 `QualityControl`、`VideoBlock`、`VideoQuality`）；常量与枚举值用全大写加下划线（`UPPER_SNAKE_CASE`，如 `QUALITY_LOW`、`VIDEO_WIDTH`）。
   - **成员变量**：类成员变量统一以 `m_` + 小驼峰开头（普通值、指针、智能指针、引用一视同仁，不加 `p` 等类型前缀，如 `m_meetingMutex`、`m_tcpServer`、`m_mediaRecorder`；存量旧代码的 `m_p*` 不为改名而硬刷，新代码与重构模块按本规范执行）；纯数据结构体（`struct`）的公开字段不加 `m_`，直接用小驼峰（如 `StreamInfo::ssrc`、`VideoBlock::frame`）。
   - **局部变量与函数**：局部变量、函数参数、普通函数名统一使用小驼峰（`camelCase`，如 `meetingEnded`、`joinedMeetings`、`leaveMeeting`）；Qt 信号 `sig_*`、槽 `slot_*` 与 UI 自动连接槽 `on_pb_*_clicked` 保持既有约定。
   - **语义精炼与去冗余**：命名直白、简短、对称、全仓术语统一（同一概念只用一个词，如统一用 `meeting` 不混用 `room`），少用晦涩缩写与超长拼接名；不保留 `cout << __func__ << endl;` 等无意义调试打印；禁止防御性兜底与死代码。
5. **构建与配置隔离**：
   - macOS 客户端构建在 `build/client`，Ubuntu 服务端构建在 `build/server`，两者互不污染且均不提交 Git。
   - `server.conf` 固定三行（IP / TCP 端口 / UDP 端口），缺失或非法必须显式失败，不做隐式降级。
   - 服务端数据库凭据仅通过环境变量或权限为 `0600` 的 `server.env` 注入，禁止写入源码或提交 Git。
6. **Git 规范**：不自动执行 `git commit`，待用户确认后按 `[类型] 简述` 提交。

## 代码地图

### `common/`
- `common/protocol.h`：版本常量（`WeMeetVersion`，`ProtocolVersion = 3`）、状态码、协议号与 37 个协议结构体定义。
- `common/trace_log.{h,cpp}`：跨平台线程安全诊断日志（`TRACE(...)`），写入 `/tmp/wemeet_trace_<PID>.log`。

### `client/`（macOS Qt 5 客户端）
| 层 | 目录 | 核心文件与职责 |
| :--- | :--- | :--- |
| 入口 | `client/` | `main.cpp`（OpenGL 3.3 Core、高 DPI、启动 `Kernel`）、`Info.plist.in`（摄像头/麦克风权限）、`server.conf.example` |
| 界面层 | `client/ui/` | `login_dialog.*`、`friend_list.*`、`friend_item.*`、`add_friend_dialog.*`、`friend_request_list_dialog.*`、`chat_dialog.*`、`chat_bubble_delegate.*`、`meeting_dialog.*`、`meeting_video_view.*`、`meeting_member_list.*`、`recording_files_dialog.*` |
| 控制层 | `client/control/` | `kernel.{h,cpp}`（TCP 连接、登录注册、断线重连与协议总分发）、`friend_manager.{h,cpp}`（好友列表、好友申请与私聊窗口）、`meeting_manager.{h,cpp}`（会议控制、媒体通道、5 SSRC 装配与心跳） |
| 媒体层 | `client/media/` | `media_session.{h,cpp}`：纯媒体会话总控（音视频采集/编解码/播放/同步/混音录制，与 UI 解耦） |
| 媒体层 | `client/media/audio/` | `audio_capture.*`（SDL2 采集）、`audio_dsp.*`（SpeexDSP 3A + `ReferenceQueue` 环形参考队列）、`audio_encoder.*` / `audio_decoder.*`（Opus 48kHz 编解码与 PLC）、`audio_jitter_buffer.*`（单路自适应有序 Jitter Buffer、40~160ms 动态水位、序号回绕与 PLC）、`audio_playback.*`（SDL2 播放设备管理与多人实时混音） |
| 媒体层 | `client/media/video/` | `camera_capture.*`（QtMultimedia AVFoundation 640×480@25fps）、`screen_capture.*`（QScreen 抓屏 + 工作线程缩放）、`simulcast_encoder.*` / `video_encoder.*`（FFmpeg H.264 双层编码）、`video_decoder.*`（工作线程解码）、`renderer.*` + `shaders/`（OpenGL 3.3 Core YUV420P 渲染）、`video_frame.h` |
| 媒体层 | `client/media/sync/` | `syncer.{h,cpp}`：以音频播放时钟为基准的摄像头音画同步决策器 |
| 媒体层 | `client/media/recording/` | `media_recorder.{h,cpp}`：独立 `RecorderThread` 执行 `RecordFrame`（YUV→RGB）、顶对齐排版与 AAC + H.264 混流 MP4 录制 |
| 网络层 | `client/network/` | `tcp_client.*`（`QTcpSocket` 分帧收发）、`udp_client.*`（`QUdpSocket` 数据报）、`rtp/{rtp_session,rtp_packeter,rtp_pacer,rtp_nack}.*`、`rtcp/rtcp_manager.*` |

### `server/`（Ubuntu 22.04 纯 C++ 服务端）
| 模块 | 目录 | 核心文件与职责 |
| :--- | :--- | :--- |
| 入口 | `server/` | `main.cpp`（`--version`、启动 `Kernel`）、`server.conf.example`、`server.env.example` |
| 业务控制 | `server/control/` | `kernel.{h,cpp}`（连接态 `fd ↔ userId` 鉴权分发与心跳）、`online_users.{h,cpp}`（在线连接映射表）、`password_hasher.{h,cpp}`（基于 `libsodium` Argon2id 的密码哈希与校验）、`user_service.{h,cpp}`（账号注册/登录、好友与私聊）、`meeting_service.{h,cpp}`（会议房间、会控、成员重连恢复与媒体流登记） |
| 网络与 SFU | `server/net/` | `tcp_server.{h,cpp}`（Epoll TCP 监听、`TcpConnection` 连接上限/空闲淘汰与 KeepAlive）、`udp_server.{h,cpp}`（SSRC 路由、纯 SSRC 动态 NAT 地址学习与订阅转发）、`quality_control.{h,cpp}`（RTCP RR 质量评估与标清/高清选层） |
| 数据存储 | `server/mysql/` | `mysql.{h,cpp}`（`libmysqlclient` 封装，`utf8mb4`）、`schema.sql`（`wechat_db` 5 张表结构） |
| 并发 | `server/thread_pool/` | `thread_pool.{h,cpp}`（固定线程数任务队列） |

### `tests/`（自动化单元测试与协议测试）
- `tests/CMakeLists.txt` + `tests/test_common.h`：轻量纯 C++ 断言宏并接入 CTest（零第三方测试库依赖，业务代码零埋点）。
- **跨平台服务端单测**（macOS / Ubuntu 双端运行）：`test_quality_control.cpp`（SFU 选层与超时）、`test_online_users.cpp`（连接态鉴权映射与冲突顶号）、`test_password_hasher.cpp`（Argon2id 哈希/长密码/非法输入校验）。
- **macOS 客户端核心算法单测**：`test_audio_jitter_buffer.cpp`、`test_audio_dsp.cpp`、`test_rtp_packeter.cpp`、`test_rtcp_manager.cpp`、`test_rtp_nack.cpp`、`test_syncer.cpp`。
- **Protocol v3 双端端到端测试**：`tests/test_protocol.py`（纯 Python 标准库，覆盖 13 项 TCP 信令 + UDP SSRC NAT 学习与 SFU 转发）。

## 关键媒体数据流

- **音频发送**：`AudioCapture (SDL2) → AudioDsp (SpeexDSP 3A) → AudioEncoder (Opus) → RtpSession → UdpClient`
- **音频接收**：`UdpClient → RtpSession → AudioPlayback → AudioJitterBuffer (按 userId 排序/解码/PLC) → 实时多人混音 → SDL2（同步送 AudioDsp 参考与 MediaSession 录制）`
- **视频发送**：`CameraCapture / ScreenCapture → SimulcastEncoder (H.264 低/高层) → RtpSession (FU-A 分片) → RtpPacer → UdpClient`
- **视频接收**：`UdpClient → RtpSession (按 SSRC/timestamp 重组) → VideoDecoder → Syncer（仅摄像头）→ Renderer`
- **质量反馈**：`RtpSession → RtcpManager / RtpNack`；服务端 `UDPServer` 按订阅过滤并结合接收端 RTCP RR 独立选择摄像头/屏幕高或低层；NACK 与 IDR 请求经 TCP 转发。
- **对象生命周期**：`Kernel` 托管在 `main()` 栈作用域内，拥有 `TcpClient`、`FriendManager` 与 `MeetingManager`；`MeetingManager` 拥有 `UdpClient`、`RtpSession`、`RtcpManager`、`RtpNack`、`MediaSession` 与纯 UI `MeetingDialog`（`RtpSession` 先于 `UdpClient` 销毁，退会时先停 `MediaSession` 再销毁 `MeetingDialog`）。

## 本地构建与联调命令

### 服务端（OrbStack `ubuntu22`）
```bash
orb -m ubuntu22 bash -c 'cd /Users/bokun/Workspace/Projects/WeMeet && cmake -S . -B build/server -DCMAKE_BUILD_TYPE=Release && cmake --build build/server -j'
orb -m ubuntu22 bash -c 'cd /Users/bokun/Workspace/Projects/WeMeet/build/server/server && ./WeMeetServer'
```

### 客户端（macOS）
```bash
cmake -S . -B build/client -DCMAKE_BUILD_TYPE=Release
cmake --build build/client -j
open /Users/bokun/Workspace/Projects/WeMeet/build/client/client/WeMeetClient.app
# 双人同机联调（新开独立实例）
open -n /Users/bokun/Workspace/Projects/WeMeet/build/client/client/WeMeetClient.app
```

### 自动化测试
```bash
# macOS 客户端 + 跨平台服务端算法单测（9 套件 / 35 用例）
ctest --test-dir build/client --output-on-failure

# Ubuntu 服务端纯 C++ 单测（3 套件 / 9 用例）
orb -m ubuntu22 bash -c 'cd /Users/bokun/Workspace/Projects/WeMeet && ctest --test-dir build/server --output-on-failure'

# Protocol v3 双端端到端测试（需先启动 WeMeetServer）
python3 tests/test_protocol.py
```

- 客户端默认通过 `127.0.0.1:8080/8081` 经 OrbStack 端口转发直连 `ubuntu22`；服务端 `UDPServer` 会自动记录每个发送端最新 `fromAddr` 完成回包路由。
- 客户端诊断日志位于 `/tmp/wemeet_trace_<PID>.log`。

## 修改导航

| 改动类型 | 优先排查路径 | 核对要点 |
| :--- | :--- | :--- |
| 登录 / 好友 / 聊天 | `client/control/{kernel,friend_manager}.*`、`client/ui/{login,friend,chat}*`、`server/control/{kernel,online_users,password_hasher,user_service}.*` | 协议字段、连接态鉴权、Argon2id 密码校验、UI 线程信号与数据库表状态 |
| 会议状态 / 重连 | `client/control/meeting_manager.*`、`client/ui/meeting_{dialog,video_view,member_list}.*`、`server/control/meeting_service.*` | 退会/被踢/重连时的设备、解码器与 SSRC 成对清理 |
| 音频采集 / 播放 / 回声 | `client/media/audio/*` | SDL2 CoreAudio 参数（48kHz/mono/960）、`AudioJitterBuffer` 自适应水位/回绕/PLC、SpeexDSP 参考帧时序、麦克风权限 |
| 摄像头 / 屏幕 / 渲染 | `client/media/video/*` | AVFoundation 像素格式与权限、OpenGL 3.3 Core 上下文、YUV 色域 |
| 同步与录制 | `client/media/sync/*`、`client/media/recording/*` | `AudioPlayback::getPlaybackMs` 同步时钟、MP4 PTS 单调递增 |
| 传输与 SFU 转发 | `client/network/*`、`server/net/{udp_server,quality_control}.*` | 5 SSRC 注册、FU-A 重组、RTCP RR 解析与选层 |
| 协议变更 | `common/protocol.h` | `_DEF_PROTOCOL_COUNT`、双端 handler 表、`static_assert` 尺寸 |
| 构建与依赖 | `CMakeLists.txt`、`client/CMakeLists.txt`、`server/CMakeLists.txt` | Homebrew `qt@5` / `ffmpeg@4` 优先路径、双端独立构建目录 |

## 后续架构演进方向

1. **弱网与多路扩展**：按需补齐解耦后的 Last-N 视频按需订阅与更细粒度的带宽估计。
2. **音画呈现与录制打磨**：按需为 `Syncer` 增加独立定时呈现调度，持续完善多路摄像头 + 屏幕共享的录制排版与弱网降级体验。
