# WeMeet 视频会议系统 — 项目交接文档

C++ Qt5 视频会议系统，功能：实时音视频通话、屏幕共享、文字聊天、好友管理、语音识别自动纪要。

## 硬性规定（必须遵守，违反会破坏现有功能）

- **媒体流（音频/视频/屏幕共享）走 RTP/RTCP over UDP**（自研私有协议），禁止回退 TCP。
- **信令**（登录/会议控制/聊天/好友）走 TCP，媒体与信令严格分离。
- **服务端源码在 `WeMeetServer/`**，本地修改后须 `scp` 同步到 VM 再编译，不能只改本地。
- **改动任何 `.h` 后必须重新 `qmake`**（否则 MOC 偏移错乱，历史踩坑多次）。
- **`server.conf` 三行强制读取**（IP / TCP 端口 / UDP 端口），缺行直接 `exit(1)`，无降级策略。
- **新功能用 feature flag 包裹**（参考 `FEATURE_LAST_N`），可一键关闭；关键逻辑保留旧路径，稳定后再清理。
- 不自动 commit，等待用户确认；提交格式 `[类型] 简述`（如 `[fix] 修复登录超时`）。

## 技术栈

| 层 | 技术 |
|---|---|
| 客户端 | Qt 5.15.2 MinGW 8.1 **32bit**（Widgets + Designer）|
| 音频 | Opus 编码 + SpeexDSP（AEC / AGC / NS）|
| 视频 | FFmpeg 4.2.2 H.264 + OpenCV 采集 + OpenGL 渲染，YUV 直出（无双重转换）|
| 网络 | Qt `QTcpSocket`/`QUdpSocket`（`TcpMediator`/`UdpMediator` 继承 `NetMediator`）|
| ASR | 独立 64 位 `WeMeetAsr.exe`（Sherpa-ONNX SenseVoice 离线模型 + Silero VAD），`QProcess` stdin/stdout JSON 行协议驱动 |
| 服务端 | Ubuntu 22.04 + GCC，**纯 C++（无 Qt）**，MySQL + BCrypt |

## 目录结构

```
WeMeetClient/            # Qt5 客户端（Windows）
├── kernel.{h,cpp}        # 核心调度：信令收发、会议生命周期、TCP 重连
├── meeting_dialog.*      # 会议主界面（音视频渲染、字幕、录制、成员管理）
├── login_dialog.*        # 登录/注册
├── friend_list.*         # 好友列表（QListView + Model + Delegate）
├── chat_dialog.*         # 私聊；chat_bubble_delegate.* 聊天气泡
├── audio/                # 采集/播放/编码/解码/DSP
├── video/                # 采集/编码/解码/OpenGL渲染/屏幕共享/Simulcast/录制
├── network/              # tcp_mediator / udp_mediator / rtp_packeter / rtcp_manager / rtp_retrans
├── asr/                  # asr_client（驱动 WeMeetAsr.exe）
├── Mediator/             # net_mediator（网络中介者基类）
├── WeMeetServer/         # C++ 服务端源码（git 跟踪，需同步到 VM）
│   ├── Kernel/           # 会议调度、SFU 转发、协议分发
│   ├── Net/              # tcp_server / udp_server / def.h（协议号，两端须同步）
│   ├── MySQL/            # 数据库封装
│   └── ThreadPool/ Task/ # 线程池 / 任务
├── WeMeetAsr/            # 独立 ASR 进程（MSVC 2019 64 位，勿与客户端 32 位混淆）
├── TEST_CHECKLIST.md     # 88 项冒烟测试清单
└── release/server.conf   # 运行配置（三行：IP/TCP/UDP）
```

## 构建

### 客户端（Windows 本机）

工具链路径（固定）：
- Qt：`D:\SDKs\Qt\5.15.2\mingw81_32\`
- MinGW：`D:\SDKs\Qt\Tools\mingw810_32\`

```bash
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"
mingw32-make -f Makefile.Release
# 产物：release/WeMeetClient.exe
```

⚠️ 编译前确认 32 位工具链优先（`.qmake.stash` 可能被 Qt Creator 污染成 64 位）。

### 服务端（Ubuntu VM）

```bash
# 本机同步源码到 VM（IP 动态，先查当前值）
scp -r WeMeetServer/* hbk@<VM_IP>:~/Desktop/QtSave/WeMeetServer/
# VM 上编译
ssh hbk@<VM_IP> "cd ~/Desktop/QtSave/WeMeetServer && make clean && make"
```

依赖：`libmysqlclient` + `bcrypt` + `pthread`（VM 已装好）。

### ASR 进程（独立）

`WeMeetAsr.exe` 用 **MSVC 2019 64 位**编译，`<filesystem>` 自动查找模型目录，`/utf-8` 标志。客户端是 MinGW 32 位，两者不能混用。

## 部署（服务端 VM）

- VM：VMware Ubuntu 22.04，桥接网络，**IP 为 DHCP 动态**（当前 `172.20.10.13`）。
- 服务端进程由 systemd 托管：`/etc/systemd/system/wemeet-server.service`（崩溃自动重启、开机自启）。
- 启动：`ssh hbk@<VM_IP> "sudo systemctl restart wemeet-server"`；日志 `/tmp/wemeet_server.log`。
- MySQL：`mysql -u root -p"Hbk_20041029" wechat_db`（表：`t_user`/`t_friend`/`t_friend_requests`/`t_meeting`/`t_meeting_member`）。
- 换 IP 后：两端 `server.conf` 同步更新即可，无硬编码宏（已迁移）。

## 关键架构（改代码前先理解）

- **SFU 双流 Simulcast**：高码率（640×480 2Mbps）+ 低码率（320×240 500kbps），服务端按接收端能力选层转发；另有订阅机制（`isSubscribed` 第一道门 + Simulcast 选层第二道门）。
- **Last-N 视频解码**：按音频活跃度 Top-4 解码，其余定格快照 + 灰名，说话秒恢复。
- **AVSync 唇音同步**：统一会话时钟 `QElapsedTimer`，音频主时钟，视频 ±80ms 同步窗口。
- **录制**：AAC + H.264 混流 MP4，独立 `QThread`，多路混音（`map<ssrc>`），无帧时写静音。
- **ASR**：`AsrClient`（QProcess）→ 48k→16k 3:1 抽取 → Silero VAD 截断 → SenseVoice 推理 → JSON 行回传 → 主视频区底部大字幕 + 纪要保存 `C:/temp/`。
- **协议**：自定义二进制协议，`_DEF_PROTOCOL_BASE=1000`，协议号定义在两端 `network/def.h` 与 `WeMeetServer/Net/def.h`（**必须保持同步**）。

## 配置

`release/server.conf`（客户端）与 `WeMeetServer/server.conf`（服务端）格式一致，三行：

```
172.20.10.13
8080
8081
```

## 测试

- 完整冒烟清单见 `TEST_CHECKLIST.md`（88 项）。
- **必须双客户端实例**（测试账号 `11111111111` / `22222222222`）。
- ⚠️ 同机双客户端只能一个开摄像头（cam0 独占）。
- 扬声器测试需耳机，避免同机声学回声。
- 信令自动化脚本：`test/wemeet_smoke_full.js`（Node.js，9 场景）。

## 遗留问题 / 下一步

- 会议聊天 `QTextBrowser` → `QListView` + `ChatBubbleDelegate`（O(n²)→O(1)，复用已有 Delegate）。
- `slot_meetingChat` / `slot_sendUserChat` 中 `strcpy` 无边界检查 → 改 `qstrncpy`。
- VM IP DHCP 动态，每次联调先确认当前 IP。
- `WeMeetAsr.exe` 需 MSVC 64 位，客户端 MinGW 32 位，编译环境注意区分。
