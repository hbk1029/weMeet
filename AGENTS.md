# WeMeet 视频会议系统 — 项目交接文档

C++ Qt5 视频会议系统，功能：实时音视频通话、屏幕共享、文字聊天、好友管理和本地录制。

## 按任务读取上下文

- 快速熟悉：先读 `README.md`，再读 `docs/ARCHITECTURE.md`；构建或部署读 `docs/BUILD.md`。
- 接续工作：读 `docs/STATUS.md` 和 `docs/PLAN.md`，再检查现场 Git 状态。
- 修改功能或排障：从 `docs/ARCHITECTURE.md` 的“修改导航”定位入口，并按 `TEST_CHECKLIST.md` 选择最小回归范围。
- 调整协议、媒体链路或部署方式：同时读 `docs/DECISIONS.md` 与相关 `docs/superpowers/specs/`；历史方案是否已落地以代码为准。
- 调整 RTC 指标、埋点、自动报告、弱网或压测：先读 `docs/rtc-metrics-definition.md` 和 `docs/rtc-test-plan.md`，再从现有 `automation/`、`stats_collector.*` 与 `test/` 入口定位；未采集指标按契约标为缺失，不写成 `0`。

## 硬性规定（必须遵守，违反会破坏现有功能）

- **媒体流（音频/视频/屏幕共享）走 RTP/RTCP over UDP**（自研私有协议），禁止回退 TCP。
- **信令**（登录/会议控制/聊天/好友）走 TCP，媒体与信令严格分离。
- **本地 `WeMeetServer/` 是服务端源码权威来源**，修改后须同步到 VM，再由 `WeMeetServer.pro` 生成 Makefile 并重编译；远端目录和远端 Git 不能反向当作源码基线。
- **改动任何 `.h` 后必须重新 `qmake`**（否则 MOC 偏移错乱，历史踩坑多次）。
- **当前本地源码要求 `server.conf` 三行强制读取**（IP / TCP 端口 / UDP 端口），缺行直接失败，无降级策略。VM 仍是旧部署时，先同步源码和三行配置再启动。
- **新功能用 feature flag 包裹**（参考 `FEATURE_LAST_N`），可一键关闭；关键逻辑保留旧路径，稳定后再清理。
- 不自动 commit，等待用户确认；提交格式 `[类型] 简述`（如 `[fix] 修复登录超时`）。

## 技术栈

| 层 | 技术 |
|---|---|
| 客户端 | Qt 5.15.2 MinGW 8.1 **32bit**（Widgets + Designer）|
| 音频 | Opus 编码 + SpeexDSP（AEC / AGC / NS）|
| 视频 | FFmpeg 4.2.2 H.264 + OpenCV 采集 + OpenGL 渲染，YUV 直出（无双重转换）|
| 网络 | Qt `QTcpSocket`/`QUdpSocket`（`TcpClient` / `UdpClient`；媒体协议由 `RtpClient` 处理）|
| 服务端 | Ubuntu 22.04 + GCC，**纯 C++（无 Qt）**，MySQL + BCrypt |

## 目录结构

```
WeMeetClient/            # Qt5 客户端（Windows）
├── kernel.{h,cpp}        # 核心调度：信令收发、会议生命周期、TCP 重连
├── meeting_dialog.*      # 会议主界面（音视频渲染、录制、成员管理）
├── login_dialog.*        # 登录/注册
├── friend_list.*         # 好友列表（QListView + Model + Delegate）
├── chat_dialog.*         # 私聊；chat_bubble_delegate.* 聊天气泡
├── audio/                # 采集/播放/编码/解码/DSP
├── video/                # 采集/编码/解码/OpenGL渲染/屏幕共享/Simulcast
├── sync/                 # AVSync：同步决策、暂存和呈现队列
├── recording/            # MediaRecorder：AAC + H.264 本地录制
├── network/              # tcp_client / udp_client
│   ├── rtp/              # RtpClient / RtpPacketer / RtpPacer / RtpRetrans
│   └── rtcp/             # RtcpManager
├── WeMeetServer/         # C++ 服务端源码（git 跟踪，需同步到 VM）
│   ├── Kernel/           # 会议调度、SFU 转发、协议分发
│   ├── Net/              # tcp_server / udp_server / def.h（协议号，两端须同步）
│   ├── MySQL/            # 数据库封装
│   └── ThreadPool/ Task/ # 线程池 / 任务
├── TEST_CHECKLIST.md     # 90 项手工回归清单（当前仍需完整实测校准）
└── <exe>/server.conf     # 客户端运行配置；位于可执行文件同目录，不是固定仓库文件
```

## 构建

### 客户端（Windows 本机）

工具链路径（固定）：
- Qt：`D:\SDKs\Qt\5.15.2\mingw81_32\`
- MinGW：`D:\SDKs\Qt\Tools\mingw810_32\`

```powershell
.\scripts\build-client.ps1 -Configuration Release -Profile dev -Clean
.\scripts\build-client.ps1 -Configuration Debug -Profile dev -Clean
```

⚠️ 编译前确认 32 位工具链优先（`.qmake.stash` 可能被 Qt Creator 污染成 64 位）。

### 服务端（Ubuntu）

```bash
bash scripts/install-server-deps.sh
bash scripts/build-server.sh Release dev
bash scripts/build-server.sh Debug dev
```

依赖：`libmysqlclient` + `bcrypt` + `crypt` + `pthread`。固定 BCrypt 源码位于 `third_party/libbcrypt/`；构建脚本显式选择 Qt 5、始终新建构建目录、运行 qmake 和 clean build。版本清单见 `docs/BUILD.md`。

## 部署（服务端）

- `dev`：VMware Ubuntu 22.04，`hbk@192.168.0.103`；桥接 IP 由 DHCP 分配，联调前必须重新核对。
- `staging`：腾讯云上海二区 `ubuntu@122.152.221.93`，实例 `ins-rzizxyp9`；公网 IP 为 `122.152.221.93`，私网 IP 为 `172.17.0.9`。客户端配置公网 IP，服务端配置私网 IP。
- 服务端进程由 `/etc/systemd/system/wemeet-server.service` 托管并在失败后自动重启；当前是否可用以 `docs/STATUS.md`、`systemctl` 和监听端口为准。
- 启动：在目标主机运行 `sudo systemctl restart wemeet-server`；日志读取 `journalctl -u wemeet-server`，不要假定存在 `/tmp/wemeet_server.log`。
- MySQL：数据库为 `wechat_db`，结构来源是 `WeMeetServer/schema.sql`，表包括 `t_user`/`t_friend`/`t_friend_requests`/`t_meeting`/`t_meeting_member`；凭据只从部署环境获取，禁止写入仓库。
- 服务端也可从工作目录权限为 `0600` 的 `server.env` 读取数据库部署变量；进程环境优先，示例文件不含真实值。
- 换 IP 后：分别更新客户端连接地址与服务端本机绑定地址；本地源码已去掉地址宏，远端旧部署须先同步重建。

## 关键架构（改代码前先理解）

- **SFU 双流 Simulcast**：当前 v2 摄像头为 320×240/500kbps 与 640×480/7Mbps；屏幕高层保持物理宽高比且不超过 1600×1000，低/高层为 1Mbps/6Mbps。编码器初值、两人会议策略和 RTCP 基准已经统一；服务端先按订阅过滤，再按接收端与被报告 SSRC 的新鲜 RR 选层。完整细节以 `docs/ARCHITECTURE.md` 和源码为准。
- **Last-N 视频解码**：按音频活跃度 Top-4 解码，其余定格快照 + 灰名，说话秒恢复。
- **AVSync 唇音同步**：位于 `sync/`，使用真实视频 SSRC、匹配发布者的音频播放时钟做 200ms/250ms 窗口决策；统一持有暂存及两帧呈现队列。`FEATURE_RTC_PER_STREAM_SYNC` 控制分流时钟，超过 100ms 无播放进展即绕过同步；完整多人实时混音仍未实现。
- **录制**：AAC + H.264 混流 MP4，独立 `QThread`，多路混音（`map<ssrc>`），无帧时写静音。
- **协议**：自定义二进制协议，`_DEF_PROTOCOL_BASE=1000`，协议号定义在两端 `network/def.h` 与 `WeMeetServer/Net/def.h`（**必须保持同步**）。

## 配置

客户端从 `QCoreApplication::applicationDirPath()/server.conf` 读取，服务端从工作目录的 `server.conf` 读取。两者格式一致，均为三行；构建脚本从 `config/<profile>/` 复制所选模板：

```
<SERVER_IP>
<TCP_PORT>
<UDP_PORT>
```

## 测试

- 完整手工回归清单见 `TEST_CHECKLIST.md`（90 项）；数量已核对，但本轮未执行双客户端完整回归。
- **必须双客户端实例**；`dev` 现有测试账号为 `11111111111` / `22222222222`，云端 `staging` 数据库当前为空，测试账号须通过注册流程创建。
- ⚠️ 同机双客户端只能一个开摄像头（cam0 独占）。
- 常规双客户端人声测试使用耳机，避免把同机声学回授误当产品回声；`test/run_acoustic_loop.ps1` 的物理 AEC 闭环例外，必须按脚本提示使用外放形成可测耦合。
- TCP 信令冒烟脚本：`test/smoke_test.py`；默认只连接当前服务，`--build`/`--restart` 会改变 VM 构建或运行状态，执行前先读脚本和 `docs/STATUS.md`。账号密码只从测试环境变量读取。
- 本地管线回归：`test/run_cpp_test.ps1 -Name pipeline_test`，无需服务端；覆盖 TCP/UDP 回环、RTP 重组、Pacer、AVSync 和合成播放时钟，已纳入 Fast；不能替代真实设备/公网媒体验收。
- 统一自动回归入口：`test/run_regression.ps1`；`Fast` 覆盖协议/RTP/信令，`Media` 可选真实设备或确定性合成媒体，`Full` 依次执行全部自动检查。Fast 与 Media 的凭据都只从 `WEMEET_TEST_ACCOUNT_*` / `WEMEET_TEST_PASSWORD_*` 环境变量读取；`-Profile` 决定默认目标配置，显式 `WEMEET_SRV` 可覆盖。

## 上下文维护

- 目标、功能范围、配置或使用方式变化时更新 `README.md`。
- 模块边界、关键链路、协议或修改入口变化时更新 `docs/ARCHITECTURE.md`；需要长期保留理由的选择更新 `docs/DECISIONS.md`。
- 当前任务、阻塞和实际验证结果更新 `docs/STATUS.md`；后续事项及完成条件更新 `docs/PLAN.md`。
- 构建、运行或测试入口变化时同步更新对应文档与本文件导航；没有事实变化时不刷新日期或创建会话日志。
