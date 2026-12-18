# WeMeet 当前架构

本文描述当前仓库实现，供定位修改和排查问题。历史设计位于 `docs/superpowers/`，其中的“目标”“待实现”或旧文件名不能替代当前代码证据。

## 系统边界

```mermaid
flowchart LR
    UI[Qt Widgets 客户端] --> K[Kernel 总控]
    K -->|TCP 信令| TS[Linux TCP Server]
    K -->|RTP/RTCP over UDP| US[UDP SFU Relay]
    TS --> DB[(MySQL)]
    US -->|按订阅与网络状态选层| K
```

- Windows 客户端负责 UI、设备采集、编解码、渲染和本地录制。
- Linux 服务端负责账号/好友/会议的权威状态、MySQL 持久化、TCP 信令广播和 UDP SFU 转发；服务端不做媒体编解码。
- 信令与媒体是硬边界：媒体失败时丢帧，不允许回退 TCP。唯一经 TCP 发送的“视频空帧”是停止显示通知，不是媒体载荷。
- 当前两端都要求三行 `server.conf`；客户端从可执行文件目录读取，服务端从进程工作目录读取。缺行或端口非法时直接失败。服务端数据库凭据另从进程环境或权限为 `0600` 的 `server.env` 读取。

## 代码地图

| 区域 | 职责 | 主要入口 |
|---|---|---|
| 应用启动 | OpenGL/高 DPI/日志/统计开关，创建单例总控 | `main.cpp`, `Kernel::getSingleInstance()` |
| 客户端总控 | UI 协调、TCP 协议分发、会议生命周期、SSRC 注册、心跳和重连 | `kernel.h/.cpp` |
| 登录/好友/私聊 | 登录注册、好友模型与请求、私聊窗口和气泡 delegate | `login_dialog.*`, `friend_list.*`, `chat_dialog.*`, `chat_bubble_delegate.*` |
| 会议 UI | 成员、聊天、媒体启停、布局、Last-N 和录制 | `meeting_dialog.h/.cpp/.ui` |
| 音频 | SDL2 48 kHz/20 ms 采集与播放，Opus 编解码，SpeexDSP | `audio/` |
| 视频 | OpenCV/屏幕采集、双层 H.264 编码、解码、OpenGL YUV 渲染 | `video/` |
| 同步 | AVSync 决策、暂存与呈现队列 | `sync/av_sync.*` |
| 录制 | AAC/H.264 合成与 MP4 封装 | `recording/media_recorder.*` |
| 网络 | TcpClient 信令、UdpClient 数据报；RtpClient 媒体收发、RtpPacer 限速、RtpRetrans 恢复；RtcpManager 反馈 | `network/`, `network/rtp/`, `network/rtcp/` |
| 测试自动化与遥测 | 测试构建中的场景控制、统一上下文、异步事件写入、真实/合成媒体、双进程编排和分层报告 | `automation/`, `telemetry/`, `test/run_regression.ps1`, `test/run_media_smoke.ps1`, `test/assert_media_smoke.py` |
| 服务端业务 | 协议分发、用户/好友/会议状态、权限和广播 | `WeMeetServer/Kernel/kernel.*` |
| 服务端网络 | TCP 连接与包接收、UDP SSRC 注册、订阅过滤、Simulcast 选层 | `WeMeetServer/Net/tcp_server.*`, `udp_server.*` |
| 服务端存储/并发 | MySQL 封装、空库结构和线程池 | `WeMeetServer/MySQL/`, `WeMeetServer/schema.sql`, `ThreadPool/`, `Task/` |

## 客户端管线与所有权

- 音频发送：`AudioCapture → AudioDsp → AudioEncoder → RtpClient → UdpClient`；接收：`UdpClient → RtpClient → AudioPlayback（每 SSRC AudioDecoder）→ SDL`。
- 视频发送：`CameraCapture / ScreenCapture → SimulcastEncoder（VideoEncoder）→ RtpClient（RtpPacketer）→ RtpPacer → UdpClient`。
- 视频接收：`UdpClient → RtpClient（RtpPacketer 重组）→ VideoDecoder → AVSync → OpenGLRenderer`。
- 反馈：`RtpClient → RtcpManager / RtpRetrans`；码率反馈调整编码层，NACK/IDR 控制请求仍由 Kernel 经 TCP 发出。
- `Kernel` 拥有 TCP、UDP、RTP、RTCP 与重传对象，负责会议条件和 SSRC 装配；`MeetingDialog` 仍拥有媒体组件并连接采集、编码、录制和界面，尚未成为纯 UI。没有新增 MediaSession 或通用媒体管理层。
- `RtpClient` 引用 `UdpClient`，必须先于后者销毁；RtpPacer 是其成员，close/退会清除队列、序列号和接收路由。RtpClient 内引用的 RTCP/重传对象在销毁前解除注入。

## 源码与部署基线

- 本地 Git 工作树中的 `WeMeetServer/` 是服务端源码权威来源。VM 目录用于构建和运行，不用于反向决定当前代码。
- 2026-10-03 已把当前本地权威源码同步到 `dev` VM 和腾讯云 `staging`；两处都由 systemd 托管，远端仍不作为源码基线。
- VM 上的 Git 只跟踪旧的 `Net/TCPServer.cpp`，而 `WeMeetServer.pro` 实际编译小写 `Net/tcp_server.cpp`；大部分部署源码、对象和二进制未跟踪，因此远端 Git 状态不能用于判断部署版本。
- 腾讯云 `staging` 是全新 Ubuntu 22.04.5：从随仓 BCrypt 源码完成 Debug/Release clean build，Release 通过 `0600 server.env` 连接空的 `wechat_db`，TCP 绑定私网 `172.17.0.9:8080`，UDP 监听 `0.0.0.0:8081`；安全组和 UFW 只开放 SSH、TCP 8080、UDP 8081。
- 2026-10-06 最近核验的 staging 候选为 `WeMeetServer 0.1.0 git=1868bf608f80_dirty protocol=1 count=44`，SHA-256 `56778f3ab73137527c445164ab8dac7fa7625fb1090bfa69e2fecd41c201784d`，systemd PID `874973`、`NRestarts=0`。部署状态会变化，联调前仍需重新检查服务、二进制摘要、配置和端口；`_dirty` 表示它是尚未提交的候选，不是新的冻结基线。

## 关键链路

### 启动、登录和信令

`main()` 配置 OpenGL 与 Qt 后创建 `Kernel`。`Kernel` 强制读取 `applicationDirPath()/server.conf`，创建 `TcpClient`、`UdpClient` 与引用该 UDP 对象的 `RtpClient`，再显示登录窗口。构建与启动脚本会把所选配置档复制到可执行文件目录。Qt 信号转为协议结构体，经 `TcpClient::sendData()` 发送；接收端按 `_DEF_PROTOCOL_BASE` 计算 handler 下标，由 `Kernel::slot_dealData()` 分派。

TCP 连接还承载心跳、断线检测和指数退避重连。断线回调会先退出 `QTcpSocket::disconnected` 信号栈，再复用 socket 建立连接并重发入会请求；只有收到成功入会回复后才把重连记为成功。服务端在 `FEATURE_TCP_REJOIN_TRACKING` 下记录异常断开的会议成员，重加入时把新 socket 重新绑定到原用户并恢复在线状态；专用互斥量串行化旧 socket 的数据库/UDP 清理和新 socket 的成员安装，避免迟到清理删除刚恢复的状态。`FEATURE_TCP_REUSE_ADDR` 允许受控重启快速重绑监听端口，`FEATURE_TCP_RECV_STATE_CLEANUP` 在连接关闭和 fd 被复用时清除分帧、发送及读写中的状态，防止新连接继承半包；关闭这些开关仍保留旧路径。服务端 `Kernel` 是用户、好友和会议信令的业务入口，MySQL 是持久化数据源；客户端模型是服务端状态的界面投影。

### 创建/加入会议

客户端先由 `ensureUdpReady()` 绑定系统分配的 UDP 端口，并为音频、摄像头高低层、屏幕高低层生成 SSRC。创建/加入请求通过 TCP 带上 UDP 端口和这些 SSRC。服务端记录成员及 SSRC，向其他成员广播；客户端收到成员信息后用 `registerRemoteSsrc()` 把 SSRC 映射到用户及音频/视频回调。`FEATURE_UDP_PROBE` 会在 RTCP 初始化时从已绑定端口发送合法的空载荷 RTP 探测包，为 Windows 防火墙/NAT 建立 UDP 回程状态；接收端按空载荷安全丢弃，媒体仍只走 UDP。

`MeetingDialog` 在首次入会时创建媒体管线；重连 rejoin 走轻量刷新，保留本地采集/编码，销毁远端摄像头解码器并清空同步状态与远端音频缓存。退出、被踢或会议结束最终进入统一清理路径，释放设备、解码器、RTCP 和 SSRC 状态。

### 音频媒体

`AudioCapture` 通过 SDL2 产生 48 kHz、mono、960 samples 的 20 ms PCM 帧。客户端 DSP/Opus 编码后由 `Kernel::slot_meetingAudio()` 检查会议发送条件，再交给 `RtpClient::sendFrame()` 使用 PT 96、48 kHz RTP 时间戳打包并经 `UdpClient` 发送。服务端按会议成员转发；接收端 `RtpClient` 按 SSRC 路由，`AudioPlayback` 为每个远端 SSRC 保持独立 Opus 解码状态。播放侧是带最小预缓冲和满队列丢旧帧的 FIFO，发生 underrun 后会退出播放态并重新积累预缓冲；它没有按 RTP 序列号或时间戳重排，不能视为完整 jitter buffer。

远端及本地 PCM 同时可进入录制混音。音频播放位置是 AVSync 主时钟，视频调度通过 `AVSync` 决定渲染、暂存或丢弃。

### 视频与屏幕共享

`CameraCapture`/`ScreenCapture` 将图像交给各自的 `SimulcastEncoder`，产生低层和高层 H.264。当前启用的 v2 路径中，摄像头为 320×240/500kbps 与 640×480/7Mbps；Hardware 屏幕尺寸根据物理桌面宽高比动态选择，当前 16:10 桌面为 800×500/1Mbps 与 1600×1000/6Mbps，Synthetic 为固定 640×360 与 1280×720。关闭 v2 开关后保留旧的摄像头 640×480/5Mbps、屏幕 640×360/1Mbps 与 1280×720/5Mbps 配置。v2 高层使用 H.264 Main profile、无 B 帧、`zerolatency` 和约 1/3 秒 VBV；强制 IDR 只影响下一帧，随后恢复编码器自动帧类型。`Kernel::slot_meetingVideo()` 选择 PT 97/98 和对应层 SSRC，`RtpClient::sendFrame()` 管理每 SSRC 序列号与 90 kHz RTP 时间戳；大 NALU 由 `RtpPacketer` 做 FU-A 分片。

`FEATURE_RTC_CAPTURE_PIPELINE_V2` 是当前启用且可一键关闭的采集/接收性能路径。摄像头通过独立 `QThread` 打开 DShow/MJPEG 640×480，驱动缓冲限制为 1；启停只投递到设备线程，避免 `read/release` 阻塞 GUI。Windows 屏幕共享由工作线程使用 GDI `StretchBlt` 直接采集到保持物理宽高比的目标尺寸，高层不超过 1600×1000，低层为一半；非 Windows 和关闭开关时仍保留原 Qt 抓屏路径。抓屏最多保留一个待处理请求，摄像头/屏幕送入 Simulcast 时只保留最新帧，预览降频，因此过载时丢弃陈旧帧而不堆积延迟。

同一开关下，每个 `VideoDecoder` 自有工作线程；`UdpClient` 在 socket 所在线程排空数据报，`RtpClient` 在同一线程完成 RTCP/RTP 分类与 FU-A 重组，再把完整 H.264 访问单元投递给解码线程，避免解码阻塞主事件循环。`FEATURE_RTC_REORDER_BUFFER` 使用 1200 字节 MTU，并按 `SSRC + RTP timestamp` 最多保留 8 个访问单元的 FU-A 分片，使乱序与 NACK 重传包只有在完整后才交付，关闭开关保留旧的单帧/1400 字节路径。UDP socket 在 bind 后请求 8MiB 收发缓冲并记录操作系统实际值；Windows 当前可获得约 8MiB 接收/64KiB 发送缓冲。视频 RTP 分片进入 `RtpPacer` 最多 4096 包的有界队列，以累计时间额度按每 0.5ms 一个 MTU 包、每次最多 2 包消费，1200 字节 RTP 包对应理论约 19.2Mbps（实际受 Qt 定时器与事件循环调度影响）；短暂发送失败保留队首并在下一 tick 重试，音频 RTP 与 RTCP 继续立即发送。解码线程到 GUI 的 Qt 信号队列尚未限界；GUI 接到并经 AVSync 选择后的帧使用 latest-frame-wins：`OpenGLRenderer` 只保留最新 YUV，并在 `paintGL()` 已持有正确上下文时上传纹理，避免每个排队帧都做 `makeCurrent/upload/doneCurrent`。这些调度均不改变端口、协议或 TCP/UDP 边界。

服务端 `UDPServer` 先用 `isSubscribed()` 过滤发布者，再根据 RTCP RR 维护的 `ReceiverState` 选择高/低层。`FEATURE_RTC_MEDIA_QUALITY_FIXES` 下，RR report block 按 RFC 3550 从 `+4` 读取 fraction lost、从 `+12` 读取 interarrival jitter，并根据被报告流的音频 48kHz/视频 90kHz 时钟换算为毫秒；选层连续好/坏计数按接收者和被报告 SSRC 分离，只有当前被转发视频层且扩展最高序列号前进的 RR 才是新观测，音频、被抑制层及重复 RR 不推进计数。`FEATURE_INDEPENDENT_SIMULCAST_LAYERS` 再把摄像头与屏幕的目标层及好/坏计数分离，某一路弱网不再把另一路一起降层；关闭开关保留共享目标层。接收端重组后交给按成员创建的 `VideoDecoder`；`OpenGLRenderer` 按 H.264 YUV420P 的 limited-range BT.601 还原 RGB，避免把 16–235 当 0–255 造成固定色阶损失。`FEATURE_LAST_N` 在 `WeMeetClient.pro` 启用，只保留活跃/固定成员的解码器，冻结者保留最后一帧。

RTCP 统计驱动码率/选层；`RtpPacketer::isRtcp()` 按 RTP 版本和原始 PT 200–204 分类，`RtpRetrans` 检测视频序列缺口并发 NACK，重试失败可升级为 TCP IDR 请求。质量修复开关启用时，音频 SSRC 仍发送 SR 但不参与视频码率调节，每份 RR 反馈最多产生一次 AIMD 决策，低/高层 SSRC 修改对应编码层；两人会议的编码器初值、成员策略和 RTCP 基准统一为摄像头 500kbps/7Mbps、屏幕 1Mbps/6Mbps。

`AVSync` 对摄像头和屏幕分别使用 200ms、250ms 介入窗口，会议侧已经把真实摄像头/屏幕 SSRC 传入同步器和 IDR 冷却键。协议中的音频、摄像头和屏幕 `captureMs` 都来自同一发布者会话 `QElapsedTimer`，所以 `FEATURE_RTCP_TIMING_FIXES` 下以音频播放 `captureMs` 为主时钟直接比较同域视频 `captureMs`；当前 SR 把“发送 SR 时的 NTP”与“最近一个 RTP timestamp”配对，不能用各流 SR 到达时间重映射已经同域的相对时钟。RTCP 仍用于丢包、RTT、Jitter 和选层。连续超窗校正最多 500ms，仍无法收敛时对该视频 SSRC 暂时绕过同步以保持画面活性，偏移回到窗口后自动恢复；关闭开关保留旧映射路径。连续丢帧触发的 IDR 请求按真实视频 SSRC 与媒体类型分别设置 2 秒冷却。

`FEATURE_RTC_AV_PRESENTATION_DELAY` 在 `AVSync::selectFrame()` 中为远端逻辑摄像头/屏幕维护至多两帧的呈现队列，使音频预缓冲与视频呈现具有可控的相对余量；本地预览继续 latest-frame-wins，停止远端流、Last-N 冻结/销毁、rejoin 和退会清理对应同步状态，关闭开关恢复原来的单帧路径。测试构建在 `AudioPlayback` 真正从 FIFO 取出 PCM 和 `OpenGLRenderer::paintGL()` 真正上传远端帧时记录证据；相对 A/V 指标用同发送端采集偏差与同接收端呈现偏差之差，不能从这个同机量测推导跨机器绝对 E2E。

`FEATURE_RTC_PER_STREAM_SYNC` 默认启用：`AudioPlayback::playbackTimeMs(audioSsrc)` 返回对应发送者的实际出队时间，使用本机 `steady_clock` 判断新鲜度，超过 100ms 没有该路播放进展返回 0，视频直接放行。关闭此开关可对比旧的全局播放时钟。此改动没有把共享音频 FIFO 改成多人实时混音器。

`VideoFrame` 保持 YUV、尺寸、captureMs 与真实 SSRC 一起流转。摄像头首次创建及 Last-N 恢复都通过 `MeetingDialog::connectCameraDecoder()` 连接到 AVSync，旧解码器的排队输出由 QPointer 和当前实例检查丢弃；屏幕用实际 SSRC 查发布者。AVSync 管理一帧超前暂存及原两帧呈现余量，OpenGLRenderer 只持有最新待上传帧。当前呈现仍由新解码帧驱动，没有独立定时释放器；低帧率/停止发流前最后两帧的显示时机仍需真实媒体验收。

### 录制

`MediaRecorder`（`recording/media_recorder.*`）在独立 `QThread` 中把混合 PCM 编为 AAC、合成画面编为 H.264。`MeetingDialog` 只按有界频率提交最新屏幕/摄像头快照和布局元数据；`FEATURE_RTC_CAPTURE_PIPELINE_V2` 下 recorder 至多保留一个待执行合成任务，后续布局覆盖为最新值，画布缩放、拼接与编码均在 recorder 线程执行，不再阻塞 GUI 或积累无界 1280×720 图像。关闭开关仍保留旧排队路径。音频 PTS 按每帧 1024 samples 单调累加，视频 PTS 对换算后的会议时间戳强制单调递增，避免复用 MP4 时出现倒退 DTS。录制文件入口仍由 `MeetingDialog` 管理。

### 配置、凭据与产物身份

`config/dev|staging|prod/` 分别保存客户端和服务端三行配置模板。`staging` 客户端写公网 IP，服务端写实例私网 IP，因为当前 TCP 服务直接绑定第一行地址；两者端口相同。Windows 脚本生成 Debug/Release 客户端目录并复制 Qt、MinGW 与第三方运行库；Ubuntu 脚本从 `WeMeetServer.pro` 生成独立构建目录，再输出服务端二进制和配置。两端 `--version` 都提供应用版本、Git Commit、编译时间、协议版本和协议数量。

服务端启动时先读取可选 `server.env`，再用同名进程环境变量覆盖。只接受数据库主机、库名、用户和密码四个键；凭据文件存在时必须是 `0600`。用户名或密码缺失会在创建网络监听前失败。当前生产服务已使用这条路径连接最小权限应用账号。

### 测试自动化边界

`FEATURE_TEST_AUTOMATION` 只由 `scripts/build-client.ps1 -TestAutomation` 启用，产物与普通 Release 分目录；同一 qmake 配置同时启用 `FEATURE_RTC_TEST_TELEMETRY`。`AutomationController` 调用 `Kernel` 和 `MeetingDialog` 的正式登录、建会、入会及媒体启停路径，测试薄接口只暴露状态和确定性输出位置。`RtcTestContext` 为每个进程维护 run/session/operation/room/user/SSRC 等公共字段，`RtcEventWriter` 通过异步有界队列写 JSONL，并在写线程内逐条刷新低频生命周期事件，避免进程异常时丢失最后证据；发布和订阅的完成点来自 `Kernel` 的实际首个 RTP 发送成功与已注册远端 SSRC 的首包回调，不以 UI 状态冒充媒体成功。队列满时普通事件可丢弃并产生累计 `telemetry_queue_drop`，关键生命周期事件优先保留。

Hardware 模式使用真实设备；Synthetic 模式用定时器产生 48 kHz PCM、摄像头 QImage 和屏幕测试图，但仍经过正式 Opus、Simulcast/H.264、RTP/RTCP、接收解码和录制链路。`synthetic_reconnect` 在同一正式链路中注入受控 TCP 断开，检查客户端重连操作、服务端成员关联、离房和三类 UDP 媒体恢复；`rtc_baseline_10m`、`rtc_soak_30m` 和 `rtc_soak_60m` 固定持续媒体并录制一分钟。Host/Guest 用协调 JSON 传递会议号，以 JSONL 记录业务事件和逐秒媒体计数；PowerShell 检查进程、systemd 与监听端口，Python 验证事件字段/生命周期、连续收发窗口、摄像头恢复、错误日志及 MP4 轨道。Windows 会停止为最小化或未暴露窗口调度 `QOpenGLWidget::paintGL()`，因此 TestAutomation 的 Guest 在整场运行中守护顶层窗口呈现条件并记录恢复事件；普通客户端不含该行为。服务端仅在 `CONFIG+=rtc_test_telemetry` 时编译 `WeMeetServer/Telemetry`，向 journal 输出单次原子写入的 `[rtc-event]` JSON；编排器按独占运行时间窗补充 `test_run_id`，不改业务协议。账号密码仅从进程环境读取，不写入事件或报告。`test/run_regression.ps1` 将协议/信令、真实设备媒体和合成媒体分为 Fast、Media、Full 三层。

TestAutomation qmake 变体还单独启用 `FEATURE_RTC_MEDIA_QUALITY_ANALYSIS` 和 `FEATURE_RTC_QOS_TELEMETRY`。`StatsCollector` 对 Synthetic 和 Hardware 的发送参考及接收输出统一记录 `frame_id/capture_ms/arrival_ms`：PCM 进入 4096 帧有界队列并按秒合并写入，视频保留逐帧轻量时间线且每秒最多一份无损样本；接收 YUV→RGB 与 PNG 编码由专用 `QThread` 顺序执行，停止时用 FIFO barrier 等待队列清空，因此观测不会在媒体/GUI 路径制造周期性停顿，也不会丢失尾部样本。`RtcQosCollector` 在媒体线程只更新有界内存计数，按 `SSRC + direction` 输出归一化 QoS、首组帧/解码/渲染和卡顿事件，未采集字段保持 `null + missing`。`test/analyzer/media_dump.py` 验证三路参考/接收证据契约，`audio_quality.py` 输出 RMS、Peak、削波、静音、FFT 对齐 SNR 和 80ms 卡顿，`video_quality.py` 在 `test/media_quality.py` 的分辨率、PSNR、SSIM、边缘保真、重复帧、FPS/P95/最大间隔与 500ms 冻结基础上增加黑帧；任一硬门禁失败都会使报告失败。`test/report/build_report.py` 聚合 JSONL 与进程资源，生成 `summary.json`、`metrics.csv`、离线 `report.html` 和最多 200 条最坏 Bad Case；manifest 固化客户端/服务端版本、PID、路径、大小和 SHA-256。普通 Debug/Release 不编译这些采样路径。

`test/netem/` 只在 Linux SFU 接口对 UDP 8081 应用 `tc/netem`，以 ingress/egress/both 和可选 peer IP 限定范围；状态文件、ERR trap 与编排器 `finally` 共同保证幂等清理。cleanup 会复核最终 qdisc/IFB 状态，失败时保留所有权状态并使报告失败；ingress 也拒绝接管已有同名 IFB。`test/headless-client/runner.py` 则是不创建 Qt 窗口的 T8a 传输客户端，复用 Python 协议布局并发出真实 RTP 头的确定性负载，覆盖 2/8 用户、订阅、心跳、传输级三路媒体启停、单端或全端重连、慢消费、停止 UDP、正常 churn 和异常断连。无 RTCP RR 的基线按 SFU 默认选层发送摄像头/屏幕高层 SSRC；`test/analyzer/headless_transport.py` 逐发布 SSRC 和媒体类型检查发送端与全部订阅端的持续覆盖和零包窗口，避免总包数掩盖视频从未转发、类型错误或中途停止。要求服务端证据的容量场景还由 `UDPServer::recvThread()` 在测试宏下按秒生成 SFU 接收、逐订阅端转发和 UDP socket 窗口；`test/analyzer/server_forward.py` 将它们与发布 SSRC/订阅用户对应，`resources.jsonl` 同步保存 runner 进程、socket 和主机级 UDP 证据。三类证据均只在内存计数，服务端快照在路由锁外进入异步队列；队列溢出使分析失败。`test/run_headless_isolated.ps1` 负责运行时账号、服务快照、journal 事件提取和按精确账号集合清理，凭据不写入文件。其负载不是可解码 codec 码流，所以只能证明控制面和 UDP/SFU 传输，解码、渲染和客观画质必须保持缺失并由 TestAutomation 或后续 T8b 验证。`test/run_server_restart_soak.ps1` 通过 staging systemd 做有节奏重启并探测 TCP 8080 与 RTP/UDP 8081；`test/run_in_room_restart_recovery.ps1` 则等待在房双方进入协调重连窗口后真实重启服务，并要求新 PID、双方重新登录/入会/订阅及重启后双向 RTP 持续收发。两者都只评价进程或传输恢复，不能证明原生 codec、解码、渲染或 P1 跨网络质量；远端 helper 清理失败同样会使报告失败。

Fast 中的 `test/audio_dsp_test.pro` 是独立原生测试目标，直接编译生产 `audio/audio_dsp.cpp` 并链接客户端同一 `libspeexdsp.dll`。它按正式 48kHz、960 样本帧驱动 `pushPlayback/processCapture`，用确定性远端参考、两帧声卡延迟、短房间冲激响应和独立双讲近端信号测量 ERLE、对齐后的近端相关度/增益及处理延迟。该层验证 AEC 算法、播放参考队列和构建依赖，不经过 Synthetic 客户端（该模式有意跳过设备 DSP），也不替代最终物理声学路径确认。

`test/run_acoustic_loop.ps1` 是独立、会发出可听测试声的物理闭环入口，不自动并入 Fast。它以正式 48kHz/960 样本格式同时打开默认或显式索引选择的 SDL 扬声器和麦克风，播放约 -19dBFS 的确定性人声频带变频多音，并把实际播放帧送入生产 `AudioDsp::pushPlayback`，同时保存参考、原始麦克风和处理后三路 WAV。测试程序还通过 Windows Core Audio 只读记录默认输入/输出端点状态、静音、音量和探针播放期间的实时输出峰值；`--capture-only` 会先播放三声提示音，再用原始峰值/RMS 校准麦克风是否真实收到人声。分析器兼容 Windows PowerShell 的 UTF-16 日志，先估计正向声学延迟，再以 1 秒滑窗寻找最强相关能量段，并要求原始相关性、测试段/静音段能量提升和原始 RMS 同时证明扬声器到麦克风的可靠耦合，并逐项报告三个门槛；不满足时返回 `NOT_EVALUATED`，ERLE/抑制字段保持缺失，不会用弱信号下的极大 dB 数冒充 PASS。可靠耦合后才检查回声投影抑制与处理后相关性。

非重连的 Hardware/Synthetic 基线复用正式 `MeetingDialog::automationSetAudio` 路径，在首次持续发流后插入 4 秒静音并重新开麦。`StatsCollector` 的逐秒 `audio.tx_pkts/rx_pkts` 用于证明传播余量后的发送端和接收端都形成零包窗口，第二个 `audio_on` 事件作为恢复起点计算首个非零窗口时延；该检查只证明媒体启停和 UDP 音频恢复，不以包数冒充人声可懂度。

### 当前信任边界

现有 TCP 连接登录后没有独立 Session 对象，多个业务 handler 仍直接消费请求结构体中的 `userId`、`meetingId` 和权限相关字段。UDP 注册和媒体 SSRC 也尚未统一绑定到经过认证的连接身份。服务端协议分发、固定数组写入和慢连接发送路径还需要补齐一致的长度检查与资源上限；这些工作属于 P3/P4，P0 只记录风险并保持当前业务行为。

## 状态与数据归属

- 账号、好友、好友请求和会议持久数据：服务端/MySQL 为权威来源。
- 当前登录用户、当前会议号、重连状态和本地 SSRC：`Kernel` 持有。
- 会议成员 UI、媒体对象、远端 SSRC 到用户映射的消费端状态：`MeetingDialog` 与 `Kernel` 协作持有，退出时必须成对清理。
- 发送序列号、RTP 重组、RTCP 统计与重传缓存：`network/` 内部持有，跨会议重置。

## 修改导航与最小验证

| 改动类型 | 先看 | 同步检查 | 最小验证 |
|---|---|---|---|
| 登录、好友、聊天 | `kernel.*`、对应 dialog/list、服务端 `Kernel` | 两端协议结构体 | `test/smoke_test.py` 对应信令 + 清单 1–7 |
| 会议生命周期/主持人控制 | 两端 `Kernel`、`meeting_dialog.*` | 清理、重连、历史状态 | 清单 6、13–19，双客户端 |
| 音频 | `audio/`、`Kernel::slot_meetingAudio`、UDP 路由 | RTP 时钟、每 SSRC 解码、录制混音 | `run_media_smoke.ps1` + 清单 8、20–23；耳机实测 |
| 视频/屏幕 | `video/`、`slot_meetingVideo`、服务端 `UDPServer` | Simulcast SSRC、IDR/NACK、Last-N、AVSync | `run_media_smoke.ps1` + 清单 9–12、20–23 |
| 协议 | 两端 `def.h` 与 handler 表 | 编号、结构布局、`_DEF_PROTOCOL_COUNT`、Python 协议工具 | 重新 qmake（若 `.h` 改动）+ TCP 冒烟 + 双端编译 |
| 构建/配置 | 两端 `.pro`、`scripts/`、`config/`、版本头文件 | 32 位工具链、三行配置、依赖版本、产物身份 | Debug/Release 构建 + `--version` + 缺失配置失败路径 |
| 服务端 | 本地 `WeMeetServer/WeMeetServer.pro` 与相关模块 | 对比并覆盖 VM 旧源码；远端 Git 不作为基线 | VM 上 qmake、clean build、`journalctl`、监听端口、信令冒烟 |
| UI `.h`/`.ui` | 对应 dialog、`.pro` | MOC/UI 生成文件不手改 | 重新 qmake + release 构建 + 相关手工项 |

## 已知约束

- 客户端固定 Qt 5.15.2 MinGW 8.1 32 位。
- 同机双实例通常只有一个能独占 `cam0`；音频回归需耳机避免反馈。
- VM 地址由 DHCP 分配；任何联调前都要核对配置，不能依赖文档中的历史 IP。
- `release/`、`Makefile*` 与 `.qmake.stash` 被忽略；生成文件不能作为权威构建配置，权威来源是 `.pro` 和脚本。
- `staging` 当前固定为腾讯云验证实例；`prod` 仍是文档保留地址，真实部署前必须替换；`dev` 地址会随 VM DHCP 变化。
- `network/def.h` 与 `WeMeetServer/Net/def.h` 是手工维护的二进制契约，修改时必须同时核对。
- `Kernel::ensureUdpReady()` 在 UDP 打开失败时明确记录媒体发送保持禁用；音视频发送路径直接丢弃失败包，不存在 TCP 媒体回退。

本地管线测试入口为 `test/run_cpp_test.ps1 -Name pipeline_test`，已纳入 Fast。它使用生产 TcpClient/UdpClient/RtpClient/RtpPacer/AVSync/AudioPlayback，验证回环传输与合成设备播放时钟；真实编码质量、设备和公网性能由 Media 验收覆盖。
