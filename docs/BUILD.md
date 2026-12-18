# WeMeet 构建、配置与依赖

## 配置档

`config/dev`、`config/staging`、`config/prod` 各有客户端和服务端三行配置示例，格式固定为 IP、TCP 端口、UDP 端口。`dev` 指向本地 VM `192.168.0.103`；`staging` 对应上海云端验证实例，客户端为公网 `122.152.221.93`，服务端为私网绑定地址 `172.17.0.9`；`prod` 使用文档保留地址，不能直接部署。

客户端配置由构建或启动脚本复制到产物目录的 `server.conf`。服务端构建产物同样包含所选档的 `server.conf`。数据库凭据来自进程环境，或服务端工作目录下权限为 `0600` 的 `server.env`；模板见 `WeMeetServer/server.env.example`。进程环境优先于文件。

## Windows 客户端

默认工具链：Qt 5.15.2 MinGW 8.1 32 位。可用 `WEMEET_QT_ROOT` 和 `WEMEET_MINGW_ROOT` 覆盖安装目录。

```powershell
.\scripts\build-client.ps1 -Configuration Release -Profile dev -Clean
.\scripts\build-client.ps1 -Configuration Debug -Profile dev -Clean
.\launch.ps1 -Configuration Release -Profile dev
```

Git Bash 可运行 `./build.sh Release dev`。脚本每次先运行 qmake，随后编译、复制三行配置、Qt 插件、MinGW 运行库和现有第三方 DLL。`-Clean` 会在编译完成后先删除输出目录中由打包脚本管理的旧根 DLL 与 Qt 插件目录，再按当前清单重建；录制、日志等运行数据不在该清理范围，避免陈旧 x64 DLL 混入 32 位包。不要只复制 `WeMeetClient.exe`：Qt、FFmpeg、OpenCV、SDL2、SpeexDSP、MinGW 运行库及 Qt 插件目录必须与 EXE 一起交付。SVG 插件的 `Qt5Svg.dll` 和当前 OpenCV highgui 构建的 `Qt5Test.dll` 属于传递依赖，也必须在根目录。Speex 目录混有未使用的 64 位 `libogg.dll`/`libspeex.dll`，32 位客户端只打包实际导入的 32 位 `libspeexdsp.dll`。打包末尾会用 MinGW `objdump` 递归检查全部 EXE、根 DLL 和插件 DLL；所有二进制必须是 `pei-i386`，32 位系统导入按 64 位 Windows 的 `SysWOW64` 核验，存在非系统且未随包提供或位数错误的依赖时构建直接失败。2026-10-07 最终普通 Release 共检查 62 个 EXE/DLL、未解析导入为 0，并在隔离 PATH 中完成 5 秒 GUI 存活检查。产物支持 `WeMeetClient.exe --version`，输出应用版本、Git Commit、编译时间、协议版本和协议数量。

客户端第三方头文件有 243 个文件被 Git 跟踪；OpenCV/FFmpeg 的 `lib`/`bin`、Opus 静态库和 SpeexDSP 运行库被忽略，迁移机器时必须按下表准备同版本的 32 位产物。

## 自动回归

自动回归使用独立测试构建，不覆盖普通 `release/`。先在当前 PowerShell 会话设置两组测试账号和密码，再执行：

```powershell
$env:WEMEET_TEST_ACCOUNT_HOST = '<host-account>'
$env:WEMEET_TEST_PASSWORD_HOST = '<host-password>'
$env:WEMEET_TEST_ACCOUNT_GUEST = '<guest-account>'
$env:WEMEET_TEST_PASSWORD_GUEST = '<guest-password>'

# 协议、RTP/RTCP 与 TCP 业务；TCP 冒烟使用上面的隔离测试账号
.\test\run_regression.ps1 -Tier Fast -Configuration Release -Profile dev

# 真实设备或确定性合成媒体
.\test\run_regression.ps1 -Tier Media -Mode Hardware -Configuration Release -Profile dev
.\test\run_regression.ps1 -Tier Media -Mode Synthetic -Configuration Release -Profile dev

# RTC-T1 受控 TCP 断线、重加入、离房和 UDP 媒体恢复
.\test\run_media_smoke.ps1 -Configuration Release -Profile dev -Mode Synthetic -ScenarioName synthetic_reconnect

# RTC-T9a 两客户端 10 分钟 QoS/首帧/卡顿/资源硬门禁
.\test\run_media_smoke.ps1 -Configuration Release -Profile staging -Mode Synthetic `
  -ScenarioName rtc_baseline_10m -VmHost 122.152.221.93 -VmUser ubuntu `
  -SshKeyPath '<staging-key.pem>'

# 30 分钟单机长稳（仍不替代两个不同网络的 P1）
.\test\run_media_smoke.ps1 -Configuration Release -Profile dev -Mode Synthetic `
  -ScenarioName rtc_soak_30m

# 60 分钟双客户端正式 codec 链路长稳
.\test\run_media_smoke.ps1 -Configuration Release -Profile dev -Mode Synthetic `
  -ScenarioName rtc_soak_60m

# UDP 8081 弱网；先 dry-run，实际运行要求远端 sudo -n
.\test\run_media_smoke.ps1 -Configuration Release -Profile staging -Mode Synthetic `
  -ScenarioName synthetic_baseline -NetworkProfile medium -NetworkDirection both `
  -NetemDryRun -VmHost 122.152.221.93 -VmUser ubuntu -SshKeyPath '<staging-key.pem>'

# 推荐入口：运行时生成隔离账号，凭据只进进程环境，结束后按精确 ID 清理并核验归零
.\test\run_headless_isolated.ps1 `
  -ScenarioPath .\test\scenarios\headless_room_8_users_2_video_smoke.json -Profile dev
.\test\run_headless_isolated.ps1 `
  -ScenarioPath .\test\scenarios\headless_room_8_users_2_video_60m.json -Profile staging `
  -SshKeyPath '<staging-key.pem>'

# 已有隔离账号时也可直接运行；账号通过 WEMEET_HEADLESS_ACCOUNTS_JSON 传入
python test/headless-client/runner.py --scenario test/scenarios/headless_churn_100.json
python test/headless-client/runner.py --scenario test/scenarios/headless_abnormal_exit_50.json
python test/headless-client/runner.py --scenario test/scenarios/headless_media_toggle.json

# staging 服务进程/监听恢复；3 秒间隔避开 systemd StartLimitBurst=5/10s
.\test\run_server_restart_soak.ps1 -Cycles 20 -IntervalSeconds 3 `
  -VmHost 122.152.221.93 -VmUser ubuntu -SshKeyPath '<staging-key.pem>'

# staging 在房传输级重启恢复；账号仍只从 WEMEET_HEADLESS_ACCOUNTS_JSON 读取
.\test\run_in_room_restart_recovery.ps1 `
  -VmHost 122.152.221.93 -VmUser ubuntu -SshKeyPath '<staging-key.pem>'

# Fast + 两种媒体模式
.\test\run_regression.ps1 -Tier Full -Configuration Release -Profile dev
```

Fast 会运行媒体分析单元测试、协议布局、RTP/RTCP C++ 测试、直接链接生产 `AudioDsp`/SpeexDSP 的 AEC C++ 门禁和 TCP 冒烟。只有 TCP 冒烟与 Media 使用四个 `WEMEET_TEST_*` 环境变量，脚本不保存账号密码。`run_regression.ps1 -Profile <name>` 会把 TCP 冒烟固定到对应的 `config/<profile>/client.conf.example`；显式 `WEMEET_SRV` 仍具有最高优先级，便于临时覆盖目标。缺少凭据时对应检查返回 SKIP，而不是尝试内置密码；无设备的 AEC 原生门禁仍会运行。

Headless 基线不生成可解码 Opus/H.264，但必须实际穿过 TCP 会议控制与 UDP/SFU 路由。SFU 在没有 RTCP RR 时默认选择高层，因此 Headless 视频发布使用注册的摄像头/屏幕高层 SSRC。普通基线还会生成 `transport-continuity.json`，逐发布 SSRC 要求发送端和全部订阅端持续有包；8 用户、8 路音频、2 路摄像头和 2 路屏幕对应 12 个发布流、96 条发送/接收检查。每条路径必须形成连续 59/29 分钟（对应 60/30 分钟场景）的非零窗口；零包或超过 2.5 秒的快照缺口会切断窗口，串行登录/订阅和最终部分窗只能占用窗口之外的明确余量。只在某一时刻收到过包、视频仅发送未转发或最长连续时长不足都会 FAIL。弱网、重连、停收和 churn 场景按各自故障契约判定，不套用该连续性门禁。

`headless_room_8_users_2_video_smoke` 与 `headless_room_8_users_2_video_60m` 还要求服务端使用 `CONFIG+=rtc_test_telemetry` 重新 qmake 和 clean build。隔离编排器从本轮开始时间提取 journal 中的 `[rtc-event]` 到 `server/events.jsonl`，再生成 `server-forward-evidence.json`；缺少 SFU 接收/转发/socket 窗口、出现 `sendto` 错误或 `telemetry_queue_drop` 都会使场景 FAIL。runner 同时写根目录 `resources.jsonl`，Windows 的 UDP 错误只能解释为主机级信号，不能当作单 socket 丢包。普通服务端 Release 不包含这些采集路径。

RTC-T5 基础分析的 Python 硬依赖单独列在 `test/requirements-quality.txt`；可先运行依赖检查，PESQ/STOI 等可选项缺失不会阻止基础报告：

```powershell
python -m pip install -r test/requirements-quality.txt
python test/analyzer/check_dependencies.py
```

媒体脚本用 `CONFIG+=test_automation` 构建到 `build/client-test-release`，交付到 `dist/client-test-release`；该配置同时定义 `FEATURE_TEST_AUTOMATION`、`FEATURE_RTC_TEST_TELEMETRY`、`FEATURE_RTC_QOS_TELEMETRY` 和 `FEATURE_RTC_MEDIA_QUALITY_ANALYSIS`。普通 Debug/Release 不定义这些宏，也不链接自动化控制器、遥测写入器、逐 SSRC QoS 或质量采样路径。Hardware 模式使用真实麦克风、摄像头和桌面；Synthetic 模式绕过设备采集，以 `standard-media/v1` 的 48 kHz 单声道 PCM、带运动块的 QImage 和 1280×720 测试图进入现有 Opus、Simulcast/H.264、RTP/RTCP、远端解码和 MP4 录制路径。两个短非重连基线都会执行一次 4 秒音频静音/恢复，并生成 `media-dump-summary.json`、`objective-quality-v1.json` 与实际播放/呈现点的 `av-sync-v1.json`；Synthetic 必须满足三路参考/接收证据、基础音视频客观质量、发送/接收零包窗口和 5 秒恢复门槛。`rtc_baseline_10m`、`rtc_soak_30m` 和 `rtc_soak_60m` 固定持续媒体并录制一分钟，输出 `qos.jsonl`、资源、`summary.json`、`metrics.csv`、离线 `report.html`、Bad Case 与带产物哈希的 manifest。Synthetic 模式有意跳过设备 DSP，AEC 由 Fast 中的原生测试覆盖。软件门禁与 Hardware 模式互补，不能代替最终真实设备声学验收。

测试机需要能以 SSH 密钥访问 VM，并保留仓库内的 `ffprobe.exe`。服务快照根据 systemd `MainPID` 从 `/proc/<pid>/exe` 解析实际运行二进制并记录路径、版本和 SHA-256，不依赖 dev/staging 用户目录；监听检查和 manifest 的地址/端口来自所选 profile 的三行客户端配置，不写死。已有测试构建时可加 `-NoBuild`，但脚本会逐行核对产物目录的 `server.conf` 与所选 profile，一旦不一致即停止，避免测错环境。媒体产物写入 `test/artifacts/media-smoke/<run-id>/`，统一汇总写入 `test/artifacts/regression/<run-id>/`。退出码为 `0=PASS`、`1=FAIL`、`2=环境不满足而 SKIP`；缺少媒体凭据会生成 SKIP 报告而不是伪报失败。

只重建测试客户端可运行：

```powershell
.\scripts\build-client.ps1 -Configuration Release -Profile dev -TestAutomation -Clean
```

## Ubuntu 服务端

在 Ubuntu 22.04 上安装依赖并构建：

```bash
bash scripts/install-server-deps.sh
bash scripts/build-server.sh Release dev
bash scripts/build-server.sh Debug dev
# RTC 测试候选，输出到带 -rtc-test 后缀的隔离目录
bash scripts/build-server.sh Release dev RtcTelemetry
```

构建目录为 `build/server-release|debug`，交付目录为 `dist/server-release|debug`；第三参数为 `RtcTelemetry` 时定义 `FEATURE_RTC_TEST_TELEMETRY`，并使用 `server-<configuration>-rtc-test` 隔离目录。普通构建默认使用 `Normal`，不会链接遥测模块。两个脚本显式选择 Qt 5；安装脚本优先构建 `third_party/libbcrypt/` 中固定提交的源码，只有该目录缺失时才回退 GitHub。构建脚本总是从 `WeMeetServer.pro` 生成 Makefile 并执行 clean build，不使用仓库或远端遗留的 Makefile。可用 `WEMEET_SERVER_BUILD_DIR`、`WEMEET_SERVER_DIST_DIR`、`WEMEET_BUILD_JOBS` 和 `WEMEET_GIT_COMMIT` 覆盖默认值。Release 构建无法从 Git 工作树取得 Commit 时会直接失败；从不含 `.git` 的源码包构建必须显式设置 `WEMEET_GIT_COMMIT`。

全新主机还需安装本机 MySQL 并初始化空数据库：

```bash
sudo apt-get install -y mysql-server
sudo mysql < WeMeetServer/schema.sql
sudo mysql
```

在 MySQL 管理终端中为部署生成独立强密码，并只授予业务所需权限：

```sql
CREATE USER 'wemeet_app'@'localhost' IDENTIFIED BY '<strong-random-password>';
GRANT SELECT, INSERT, UPDATE, DELETE ON wechat_db.* TO 'wemeet_app'@'localhost';
FLUSH PRIVILEGES;
```

启动前在服务端工作目录准备：

```bash
cp WeMeetServer/server.env.example dist/server-release/server.env
chmod 600 dist/server-release/server.env
# 编辑 server.env，填入部署账号；不要提交该文件
cd dist/server-release
./WeMeetServer --version
./WeMeetServer
```

2026-10-03 已在全新腾讯云 Ubuntu 22.04.5 实例上完成依赖安装、MySQL 8.0.46 初始化、Debug/Release clean build、`0600 server.env`、systemd 启动和重启验证。Release SHA-256 为 `273b0be60d80891a37c2bda44636ff19b51b619b73b2bfff42f9bf3b80024452`，Debug 为 `3f884f6e0d2acbb258abc458696dd483f145e8cfc2427a88f2d76cfc1d548741`。干净 Ubuntu 的 P0 验收项已通过；跨公网媒体质量和长稳仍属于后续验收。

## 已核验版本

| 组件 | 当前基线 |
|---|---|
| Ubuntu / Kernel | 本地 VM 22.04 / 6.8.0-111；腾讯云 22.04.5 / 5.15.0-190 |
| GCC / CMake / qmake | 11.4.0 / 3.22.1 / 3.1 |
| 服务端 Qt / MySQL | Qt 5.15.3；本地 VM 8.0.45，腾讯云 8.0.46 |
| BCrypt | `trusch/libbcrypt` 提交 `d6523c370de6e724ce4ec703e2449b5b028ea3b1`，源码随仓交付；静态库 SHA-256 `6e70834da3a62f2a1673c66cb488953cd1ca5648980eae3c71be5d0aab7d6bc3` |
| 客户端 Qt / MinGW | Qt 5.15.2 / MinGW 8.1，32 位 |
| FFmpeg / libx264 | `git-2020-03-01-1281399` / x264 源提交 `1771b55` |
| Opus | 1.4 |
| SpeexDSP | 当前 DLL 未携带可读版本；SHA-256 `1AFBEC38335CEEE4C6B15D9F90AFE74F9CBE16FF3710AEE206BFEF73A21EFB7D`，替换前必须重新核验 AEC/AGC/NS |
| SDL2 / OpenCV / OpenGL | 2.0.10 / 4.2.0 / 3.3 Core |

## 当前固定容量与路径

| 类别 | 当前值或位置 |
|---|---|
| 服务端线程池 | 最少 4、最多 32、全局任务队列 256 |
| 音频播放 FIFO | 预缓冲 5 帧、上限 15 帧；不是按 RTP 序号重排的 jitter buffer |
| AEC 远端帧队列 | 30 帧；AEC 尾长 500 ms |
| RTP 重传缓存 | 每 SSRC 256 包 |
| Last-N | 4 路；500 ms 决策、10 s 冻结、60 s 活跃记录清理 |
| 摄像头 Simulcast | v2 为 320×240/500 kbps、640×480/7 Mbps；关闭开关保留旧路径 |
| 屏幕 Simulcast | v2 保持物理宽高比，高层不超过 1600×1000/6 Mbps、低层为一半/1 Mbps；Synthetic 固定 640×360、1280×720 |
| 录制 | H.264 5 Mbps、AAC 192 kbps；AppData 的 `records/` |
| 诊断日志 | 当前仍写死到 `C:\temp\wemeet_trace_<pid>.log`，后续迁移到用户日志目录 |

## 本地管线回归

无需服务端或测试账号：

```powershell
.\test\run_cpp_test.ps1 -Name pipeline_test
.\test\run_cpp_test.ps1 -Name rtp_packeter_test
```

脚本每次运行 qmake，使用同一套 32 位 Qt/MinGW，构建日志位于 `test/artifacts/cpp-tests/`。两项已纳入 Fast；pipeline_test 使用真实 TCP/UDP 回环，检查 Pacer 的容量、重试和清理，RTP/RTCP 路由、同步呈现及合成音频设备的按流播放时钟，不需要打开麦克风/扬声器。源码路径已拆到 `network/rtp/`、`network/rtcp/`、`sync/`、`recording/`；不再维护旧 Mediator 兼容文件。
