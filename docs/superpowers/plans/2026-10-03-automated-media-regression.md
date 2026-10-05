# WeMeet 自动化媒体回归计划

状态：工作包 1–4、工作包 5 的确定性基线和工作包 6 已完成并通过；扩展故障场景待执行
目标阶段：P0 基线冻结
适用平台：Windows 客户端 + Ubuntu 服务端

## 结论

项目可以建立一套可重复的双客户端自动测试流程。推荐采用“应用内测试控制器 + PowerShell 进程编排 + Python/ffprobe 结果断言”，不使用依赖窗口位置和焦点的像素点击脚本。

真实设备模式使用当前麦克风、单路摄像头和桌面采集，自动验证媒体管线是否真正产生、传输、接收和录制数据。合成模式使用确定性 PCM 和图像，使没有摄像头和麦克风的机器也能执行编解码、UDP 传输、远端解码和录制回归。声音清晰度、回声、花屏和主观流畅度保留一次简短人工验收。

## 现有基础

- `Kernel::slot_loginData()`、`slot_meetingCreate()` 和 `slot_meetingJoinHistory()` 已提供可复用的登录、建会和指定会议号加入入口。
- `MeetingDialog` 已集中管理麦克风、摄像头、屏幕共享和录制启停。
- `StatsCollector` 已按秒输出音频、摄像头和屏幕的发送/接收统计。
- `MediaRecorder` 已输出 AAC + H.264 MP4，并提供开始/停止信号。
- `test/smoke_test.py` 已覆盖双账号登录、建会、入会、聊天和清理。
- 仓库自带 `ffprobe.exe`，可直接检查录制轨道、时长和编码格式。

命令行场景控制器、机器可读事件、统计/录制输出、双进程编排、自动断言、确定性合成媒体源和统一分层入口均已落地。待扩展的是屏幕互斥、TCP 重连和弱网注入等独立故障场景。

## 2026-10-03 实施结果

- 测试构建与普通 Release 均通过 qmake；普通 Release 没有 `FEATURE_TEST_AUTOMATION`、控制器源码或对象。
- 真实设备双客户端运行 `20261003-154545-390f7d79` 为 PASS：参与人数 2，两个进程退出码 0。
- 音频发送/接收最长连续窗口为 50/49，摄像头为 31/32，屏幕为 32/32；摄像头重启 0.736 秒恢复。
- 录制时长 23.979 秒、大小 6,841,968 字节，包含 H.264 与 AAC；日志扫描无命中。
- 服务端前后 PID `3476`、`NRestarts=47` 均未变化，TCP/UDP 监听保持正常。
- 实施中修复 RTCP PT 解析、Windows UDP 回程首包和录制 PTS 单调性；首次完整实机证据见 `test/artifacts/media-smoke/20261003-154545-390f7d79/report.md`。
- 最终 Hardware 复验 `20261003-161253-0f5eae8a` 为 PASS：音频 50/49、摄像头 31/31、屏幕 32/31，摄像头 0.776 秒恢复，录制 24.0 秒、10,255,133 字节。
- Synthetic 运行 `20261003-160725-719af89f` 为 PASS：音频 50/49、摄像头 32/31、屏幕 32/31，录制 23.979 秒且含 H.264 + AAC；日志确认未初始化摄像头、麦克风和桌面采集。
- Fast 运行 `20261003-161230-fee707ff` 为 PASS；缺少媒体凭据时已验证生成 SKIP 报告并返回退出码 2。

## 总体结构

```text
test/run_media_smoke.ps1
  ├─ 构建 FEATURE_TEST_AUTOMATION 客户端
  ├─ 记录服务端 PID / NRestarts
  ├─ 启动 Host 客户端
  ├─ 读取 Host 事件流中的 meetingId
  ├─ 启动 Guest 客户端并加入
  ├─ 按场景时间线控制媒体启停
  ├─ 收集两个客户端的 events.jsonl / stats.jsonl / trace.log
  ├─ 调用 test/assert_media_smoke.py
  └─ 调用 ffprobe，生成 report.json 和 report.md
```

每次运行使用独立目录：

```text
test/artifacts/media-smoke/<run-id>/
├─ host/events.jsonl
├─ host/stats.jsonl
├─ host/trace.log
├─ host/recording.mp4
├─ guest/events.jsonl
├─ guest/stats.jsonl
├─ guest/trace.log
├─ server-before.json
├─ server-after.json
├─ report.json
└─ report.md
```

`test/artifacts/` 加入 Git 忽略规则，不保存账号密码。

## 工作包 1：测试构建与隔离（已完成）

修改范围：

- `WeMeetClient.pro`
- `scripts/build-client.ps1`
- `main.cpp`
- 新增 `automation/automation_controller.h/.cpp`

实现方式：

1. qmake 仅在 `CONFIG+=test_automation` 时增加 `FEATURE_TEST_AUTOMATION`，并编译测试控制器。
2. 普通 Debug/Release 构建不包含自动控制入口，产品行为保持不变。
3. 构建脚本增加 `-TestAutomation` 开关，产物输出到独立目录，避免覆盖正式 Release。
4. 自动模式要求显式传入 `--test-automation`、`--role host|guest`、`--run-id`、`--artifact-dir` 和 `--scenario`。
5. 测试账号和密码从 `WEMEET_TEST_ACCOUNT_*` / `WEMEET_TEST_PASSWORD_*` 环境变量读取，不出现在进程命令行、日志和报告中。
6. 自动模式不写入 `QSettings` 登录凭据；Host/Guest 的事件、统计、日志和录制使用各自的测试产物目录。

验收：

- 普通 Release 的 `--version` 和行为不变。
- 测试构建缺少必要参数时立即失败，退出码非零。
- 两个测试实例生成完全隔离的目录和日志。

## 工作包 2：机器可读的业务状态（已完成）

修改范围：

- `kernel.h/.cpp`
- `meeting_dialog.h/.cpp`
- `automation/automation_controller.*`

在 `FEATURE_TEST_AUTOMATION` 下增加薄测试接口，不复制业务逻辑：

- 登录仍调用 `Kernel::slot_loginData()`。
- Host 建会仍调用 `Kernel::slot_meetingCreate()`。
- Guest 加入仍调用 `Kernel::slot_meetingJoinHistory()`。
- 媒体启停由 `MeetingDialog` 的测试包装函数调用现有 `start/stop` 路径。
- 录制测试允许指定本次运行的确定性输出路径。

业务回复处理函数写入 JSONL 事件：

```json
{"event":"login_ok","userId":1}
{"event":"meeting_created","meetingId":123456789}
{"event":"meeting_joined","meetingId":123456789}
{"event":"member_ready","count":2}
{"event":"audio_on"}
{"event":"camera_on"}
{"event":"screen_on"}
{"event":"recording_started","path":"..."}
{"event":"recording_stopped","path":"..."}
{"event":"scenario_complete"}
```

所有状态都设置超时：登录 10 秒、建会 10 秒、加入 15 秒、媒体首包 10 秒。超时写入 `test_failed` 事件并以非零退出码结束。

验收：Host/Guest 无需点击窗口即可完成登录、创建/加入会议和正常退出，会议在服务端完成清理。

## 工作包 3：真实设备基线场景（已完成）

新增：

- `test/scenarios/media_baseline.json`
- `test/run_media_smoke.ps1`

默认时间线：

| 时间 | Host | Guest | 自动断言 |
|---|---|---|---|
| 0–5 秒 | 登录、建会 | 登录、加入 | 两端进入同一会议，成员数为 2 |
| 5–13 秒 | 开麦 | 接收 | Host 音频发送与 Guest 音频接收连续非零 |
| 13–21 秒 | 开摄像头 | 接收 | Host 摄像头发送与 Guest 解码帧连续非零 |
| 21–29 秒 | 摄像头保持，开屏幕共享 | 接收 | 摄像头与屏幕是独立流，Guest 收到屏幕帧 |
| 29–44 秒 | 开始录制 | 保持接收 | 录制定时持续至少 10 秒 |
| 44–49 秒 | 停止再开启摄像头 | 接收 | Guest 在限定时间内恢复摄像头帧，覆盖 IDR 恢复 |
| 49–55 秒 | 停止屏幕、录制、麦克风 | 保持在线 | 对应发送统计归零，MP4 完成写尾 |
| 55 秒后 | 结束会议 | 正常退出 | 两进程正常退出，服务端仍稳定 |

设备约束：

- 只有 Host 打开 `cam0`。
- 第一版只要求 Host→Guest 的音频客观链路；双向听感另做人工项，避免同机回声。
- 屏幕采集使用真实桌面，不依赖窗口坐标。
- 执行前检查摄像头占用、麦克风设备和可写录制目录；不满足时返回 `SKIP`，不伪报 `PASS`。

## 工作包 4：统计和录制断言（已完成）

新增：

- `test/assert_media_smoke.py`
- `test/media_report.py`

客观通过条件：

1. Host/Guest 均正常登录并进入同一会议。
2. 音频阶段至少连续 3 个统计窗口满足 Host `audio.tx_pkts > 0` 且 Guest `audio.rx_pkts > 0`。
3. 摄像头阶段至少连续 3 个窗口满足 Host `camera.tx_fps > 0` 且 Guest `camera.rx_fps > 0`。
4. 屏幕阶段至少连续 3 个窗口满足 Host `screen.tx_fps > 0` 且 Guest `screen.rx_fps > 0`。
5. 摄像头重开后 Guest 在 5 秒内重新收到帧。
6. 两个客户端日志不包含初始化失败、编码失败、解码失败、断言或崩溃关键字。
7. 录制文件存在且大于最小体积；`ffprobe` 检出 H.264 视频轨、AAC 音频轨和合理时长。
8. 测试前后 `wemeet-server.service` PID 不变，`NRestarts` 不增加，TCP/UDP 监听仍存在。
9. 测试创建的会议已结束，两个客户端退出码为 0，无残留测试进程。

报告同时保留原始数值，阈值不只输出布尔结果，方便分析退化趋势。

## 工作包 5：确定性合成媒体（核心基线已完成）

真实设备基线通过后，再添加合成模式：

- 48 kHz 单声道固定频率 PCM，进入现有 Opus 编码和 RTP 路径。
- 带帧号、时间戳和运动色块的 QImage，进入现有 Simulcast/H.264 编码路径。
- 可重复的 1280×720 屏幕测试图，进入屏幕编码路径。

合成源只在 `FEATURE_TEST_AUTOMATION` 下存在。它用于无人值守回归和故障定位，不代替真实摄像头、麦克风及桌面采集验证。

已实现场景：

- `synthetic_baseline`：确定性音频、摄像头、屏幕和录制。

当前基线已包含一次摄像头停止/重开和 IDR 恢复。后续扩展为独立场景：

- `camera_restart`：多次启停摄像头并验证重复恢复。
- `screen_mutex`：两端竞争屏幕共享，验证互斥状态。
- `reconnect`：中断 TCP 后验证重连和会议恢复。
- `weak_network`：配合现有 `test/net_proxy.py` 注入丢包、延迟和抖动。

## 工作包 6：统一入口与回归分层（已完成）

最终命令：

```powershell
# 快速协议与信令检查
.\test\run_regression.ps1 -Tier Fast

# 真实设备双客户端媒体基线
.\test\run_regression.ps1 -Tier Media -Mode Hardware

# 无人值守合成媒体回归
.\test\run_regression.ps1 -Tier Media -Mode Synthetic

# 全部自动检查并生成汇总报告
.\test\run_regression.ps1 -Tier Full
```

分层内容：

| 层级 | 内容 | 目标时长 |
|---|---|---|
| Fast | Python 协议布局、C++ RTP/RTCP、TCP 业务冒烟 | 数十秒 |
| Media Hardware | 两个真实客户端、单摄像头、麦克风、屏幕、录制 | 约 1–2 分钟 |
| Media Synthetic | 确定性双客户端媒体、启停和恢复 | 约 1–2 分钟 |
| Full | Fast + Hardware/Synthetic + 服务端稳定性检查 | 数分钟 |

脚本退出码：`0=PASS`、`1=FAIL`、`2=环境不满足而 SKIP`。任何步骤失败都执行 finally 清理客户端进程和测试会议，同时保留诊断产物。

## 必须保留的人工检查

以下内容无法仅靠计数器可靠判断，自动流程完成后仍需一次约 5 分钟人工验收：

- 人声是否清晰、是否有电流声、回声或明显断续。
- 摄像头是否存在绿条、花屏、黑白条纹或色彩异常。
- 屏幕共享的文字清晰度、主观卡顿和缩放效果。
- 录制回放的主观音画同步。

人工检查只记录主观质量；媒体是否发送、接收、解码和写入文件由自动流程提供证据。

## 实施顺序和阶段出口

1. 工作包 1–2 已完成：自动登录、建会、入会和退出通过。
2. 工作包 3–4 已完成：真实设备媒体与录制已生成 PASS 报告。
3. 工作包 5 的确定性合成基线已完成；摄像头重复重启、屏幕互斥、重连和弱网作为后续场景扩展。
4. 工作包 6 已完成：Fast、Media Hardware、Media Synthetic 均由统一入口执行并生成分层报告。
5. 下一步用当前普通 Release 完成人工质量验收，并在干净 Ubuntu 上完成服务端可复现验证。

P0 最低完成线是工作包 1–4通过，再补一次人工质量检查。合成媒体和弱网场景可以继续作为 P1/P4 的自动回归基础。
