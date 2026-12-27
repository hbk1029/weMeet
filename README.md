# WeMeet

WeMeet 是一个自托管的实时音视频会议系统，由 **macOS (`arm64`) C++/Qt 5 客户端** 与 **Ubuntu 22.04 (`arm64`) C++ 服务端** 组成。系统采用信令与媒体分离架构：账号、好友、聊天与会议控制走 **TCP**，实时音频、摄像头视频与屏幕共享走自研 **RTP/RTCP over UDP**（服务端负责 SFU 选择性转发）。

## 核心功能

- **账号与社交**：用户注册、登录、账号切换、好友管理、好友请求、在线状态同步与私聊
- **会议控制**：创建/加入/退出/结束会议、会议历史、会议文字聊天、主持人踢人与禁言、心跳保活与断线重连
- **实时音频**：48 kHz 单声道 20 ms 帧，SDL2 (CoreAudio) 采集与多人实时混音播放（单人直出、多人 `tanh` 软限幅）、每说话人独立自适应 `AudioJitterBuffer`（40~160ms 动态缓冲、65535 序号回绕、Opus PLC 60ms 补帧）、Opus 编解码、SpeexDSP 3A (AEC / ANS / AGC)
- **实时视频与屏幕共享**：QtMultimedia (AVFoundation) 摄像头采集、桌面抓屏、FFmpeg H.264 双层 Simulcast 编码、OpenGL 3.3 Core YUV 渲染（独立 GLSL 着色器 + macOS Display P3 色域映射）
- **弱网与同步**：RTCP 反馈与 Simulcast 自适应选层、NACK 丢包重传与 IDR 关键帧恢复、以音频播放时钟为主时钟的摄像头音画同步、低延迟屏幕共享直通渲染
- **本地录制**：独立录制线程 AAC + H.264 多路混音与分屏/画廊合流输出 MP4

## 目录结构

```text
WeMeet/
├── CMakeLists.txt                   # 统一构建入口（macOS 编 client，Linux 编 server）
├── README.md
├── AGENTS.md
├── common/                          # 双端共享定义
│   ├── protocol.h                   # 协议号、结构体、版本与布局断言（唯一共享定义）
│   └── trace_log.{h,cpp}            # 跨平台线程安全诊断日志（输出至 /tmp/）
├── client/                          # macOS Qt 5 客户端（四层架构）
│   ├── CMakeLists.txt
│   ├── main.cpp
│   ├── Info.plist.in                # macOS 摄像头 / 麦克风权限声明
│   ├── server.conf.example          # 客户端连接配置模板
│   ├── ui/                          # 1. 界面层（登录、好友、聊天、会议、录制窗口）
│   ├── control/                     # 2. 控制层（Kernel / FriendManager / MeetingManager）
│   ├── media/                       # 3. 媒体层（media_session + audio / video(+shaders) / sync / recording）
│   └── network/                     # 4. 网络层（tcp / udp / rtp(RtpSession,RtpNack,RtpPacer) / rtcp）
├── server/                          # Ubuntu 22.04 C++ 服务端
│   ├── CMakeLists.txt
│   ├── main.cpp
│   ├── server.conf.example          # 服务端监听配置模板
│   ├── server.env.example           # 数据库凭据模板
│   ├── control/                     # 业务控制（Kernel / OnlineUsers / UserService / MeetingService）
│   ├── net/                         # Epoll TCP 信令服务 + UDP 纯 SSRC NAT 学习与 SFU 选层转发
│   ├── mysql/                       # MySQL 封装、schema.sql 与内嵌 bcrypt
│   └── thread_pool/                 # 固定线程数线程池与任务队列
└── tests/                           # 自动化测试（8 个 C++ 核心单测 + Protocol v3 端到端测试）
    ├── CMakeLists.txt               # 接入 CTest（macOS 8 套件，Ubuntu 服务端 2 套件）
    ├── test_common.h                # 轻量纯 C++ 断言宏（零第三方测试库依赖）
    ├── test_*.cpp                   # 音频/RTP/RTCP/NACK/同步/SFU 选层/在线鉴权单元测试
    └── test_protocol.py             # Protocol v3 双端 13 项 TCP + UDP 端到端测试
```

## 技术栈

| 端 | 模块 | 技术 |
| :--- | :--- | :--- |
| 客户端 | 框架与 UI | macOS (`arm64`) + Qt 5.15 (`Core` / `Gui` / `Widgets` / `Network` / `Multimedia` / `OpenGL`) |
| 客户端 | 音频 | SDL2 (CoreAudio) + Opus + SpeexDSP |
| 客户端 | 视频与录制 | QtMultimedia (AVFoundation) + FFmpeg 4 (`x264` / `AAC`) + OpenGL 3.3 Core |
| 服务端 | 网络与并发 | Ubuntu 22.04 + GCC + Epoll + POSIX Threads |
| 服务端 | 存储与安全 | MySQL 8 (`libmysqlclient`) + 内嵌 `bcrypt` |
| 构建 | 构建系统 | CMake 3.16+（客户端产物输出至 `build/client`，服务端输出至 `build/server`） |

## 依赖安装

### 服务端（Ubuntu 22.04，本地使用 OrbStack `ubuntu22`）

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake default-libmysqlclient-dev libcrypt-dev pkg-config mysql-server
```

初始化数据库与最小权限账号：

```bash
sudo service mysql start
sudo mysql < server/mysql/schema.sql
sudo mysql -e "CREATE USER IF NOT EXISTS 'wemeet_app'@'localhost' IDENTIFIED WITH mysql_native_password BY '<your-password>'; GRANT SELECT, INSERT, UPDATE, DELETE ON wechat_db.* TO 'wemeet_app'@'localhost'; FLUSH PRIVILEGES;"
```

### 客户端（macOS Apple Silicon）

```bash
brew install qt@5 cmake pkgconf ffmpeg@4 sdl2 opus speexdsp
```

## 构建与运行

### 1. 编译并启动服务端（Ubuntu 22.04 / OrbStack `ubuntu22`）

```bash
# 在 Mac 终端通过 OrbStack 进入 ubuntu22，或直接用 orb -m ubuntu22 执行
cmake -S . -B build/server -DCMAKE_BUILD_TYPE=Release
cmake --build build/server -j

# 首次运行准备数据库凭据文件（权限必须为 0600，切勿提交到 Git）
cp server/server.env.example build/server/server/server.env
chmod 600 build/server/server/server.env
# 编辑 build/server/server/server.env 填入数据库账号与密码

cd build/server/server
./WeMeetServer --version
./WeMeetServer
```

### 2. 编译并启动客户端（macOS）

```bash
cmake -S . -B build/client -DCMAKE_BUILD_TYPE=Release
cmake --build build/client -j

# 查看版本与协议信息
./build/client/client/WeMeetClient.app/Contents/MacOS/WeMeetClient --version

# 启动客户端
open ./build/client/client/WeMeetClient.app

# 同机多开联调（启动第二个独立窗口）
open -n ./build/client/client/WeMeetClient.app
```

### 3. 运行自动化测试

```bash
# macOS 客户端 + 跨平台服务端核心算法单测（8 套件 / 32 用例）
ctest --test-dir build/client --output-on-failure

# Ubuntu 服务端纯 C++ 单测（2 套件 / 6 用例）
ctest --test-dir build/server --output-on-failure

# Protocol v3 双端端到端测试（需先启动 WeMeetServer）
python3 tests/test_protocol.py
```

也可以直接用 **Qt Creator** 打开根目录 `CMakeLists.txt`，选择 `Desktop Qt 5.15.19 (arm64)` Kit 构建与调试。

## 运行配置与日志

- **网络配置 `server.conf`**：两端均强制读取固定三行配置（缺行或端口非法会直接启动失败）：
  ```text
  <SERVER_IP>
  <TCP_PORT>
  <UDP_PORT>
  ```
  - 服务端读取工作目录下的 `server.conf`（构建时默认自动复制 `server/server.conf.example`：`0.0.0.0` / `8080` / `8081`）。
  - 客户端读取 `WeMeetClient.app/Contents/Resources/server.conf`（构建时默认自动复制 `client/server.conf.example`：`127.0.0.1` / `8080` / `8081`，经由 OrbStack 本地端口转发直通 `ubuntu22` 的 TCP 8080 与 UDP 8081）。
- **数据库凭据 `server.env`**：服务端优先读取进程环境变量（`WEMEET_DB_HOST` / `WEMEET_DB_NAME` / `WEMEET_DB_USER` / `WEMEET_DB_PWD`），其次读取工作目录下权限为 `0600` 的 `server.env`。
- **客户端诊断日志**：运行后自动输出至 `/tmp/wemeet_trace_<PID>.log`。

## 协议概览

私有二进制协议统一定义在 `common/protocol.h`（`ProtocolVersion = 3`，协议总数 `_DEF_PROTOCOL_COUNT = 37`，按业务域划分为 `1001~1099` 账号连接、`1101~1199` 好友私聊、`1201~1299` 会议会控、`1301~1399` 媒体控制；服务端严格基于连接态 `fd ↔ userId` 鉴权，不再信任请求包内身份字段），并通过 `static_assert` 在编译期校验两端关键结构体布局一致性。
