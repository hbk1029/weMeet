# WeMeet RTC 测试体系实施计划

状态：RTC-T0～T6、RTC-T8a 基础功能、RTC-T9a、60 分钟双客户端单机长稳与 20 次有节奏服务进程恢复已完成；RTC-T7 工具已完成但全档准出未关闭；有效 8 用户传输长稳已得到可复现规则下的 FAIL，RTC-T8/T9 高阶项待定位和推进

更新时间：2026-10-18

本文是 RTC 测试体系的实施顺序、阶段边界、产物和验收条件的权威来源。指标、公式、字段和阈值以 `rtc-metrics-definition.md` 为准；当前实现与部署状态仍以 `STATUS.md` 和源码为准。

## 当前基线

仓库已经具备 `FEATURE_TEST_AUTOMATION` 隔离的测试客户端、双进程 PowerShell 编排、Hardware/Synthetic 媒体源、统一事件上下文、逐 SSRC QoS/首帧/卡顿 JSONL、进程资源、MP4/日志/服务稳定性断言、JSON/CSV/离线 HTML/manifest，以及 Fast/Media/Full 统一入口。2026-10-06 的最终 Fast 和 10 分钟 RTC Baseline Synthetic 均为 PASS；P0 的确定性视频质量、生产 AudioDsp/SpeexDSP AEC 与物理声学门禁继续保留。

现有闭环已经能按 `test_run_id/room_id/session_id/user_id/ssrc` 归因登录、会议控制、正式编解码、RTP/RTCP over UDP、首帧、QoS、卡顿、进程资源、远端呈现、相对 A/V 同步和录制，并形成分位数准出。标准媒体 dump、基础音视频质量、UDP netem、Headless 传输并发/生命周期、60 分钟双客户端单机长稳和 20 次有节奏服务进程/监听恢复已有真实报告；8 用户 staging 传输长稳也已形成有效 FAIL 证据。尚未完成的是精确跨机器 E2E、完整 PESQ/STOI/VMAF/AEC 扩展、生产 codec Headless 媒体启停与带宽容量、全档弱网恢复准出、8 用户传输失败定位与复跑、60 分钟原生 codec 多人和在房媒体跨服务重启。

源码与原始需求存在以下差异，后续计划以源码为准：

- SFU 已按订阅过滤并根据 RTCP 状态选择 Simulcast 层，不是无条件全转发。
- 当前每个 `VideoDecoder` 已有独立工作线程，GUI 只保留最新待呈现 YUV 帧并在 `paintGL()` 上传。
- 当前 RTCP 核心实现 SR/RR；恢复路径是 NACK 加自定义 TCP IDR 请求，标准 RTCP PLI 尚未实现。
- 音频播放使用有界 FIFO，不是按 RTP 序号重排的完整 Jitter Buffer。
- `StatsCollector` 仍负责业务媒体和质量时间线；新增 `RtcQosCollector` 负责按 SSRC/方向的测试 QoS。两者口径不能混用，Synthetic/Hardware 的采集 FPS 仍以独立采集时间线为准。

## 范围与原则

### 本路线包含

- 标准化事件、逐秒 QoS、首帧、卡顿、资源和稳定性指标。
- 可重复的真实设备与确定性合成媒体场景。
- 接收端媒体证据和本地客观质量分析。
- UDP 弱网、双客户端基线、8 人压力和长稳场景。
- CSV、JSON、静态 HTML 报告和自动准出。

### 本路线不包含

- RTC 主链路重构或媒体回退 TCP。
- ICE/TURN、媒体加密、硬编硬解、50 人 SFU、AI/ASR。
- 在指标闭环前引入时序数据库、在线大盘或云端测试平台。
- 把当前初始阈值描述为外部产品 SLA。

### 实施原则

- 每轮只完成一个可独立验证的小目标；普通 Debug/Release 行为保持不变。
- 新测试能力用 feature flag 隔离，优先复用 `AutomationController`、正式媒体链路和现有脚本。
- 高频媒体路径只做内存计数或写入异步有界队列；磁盘写入由低频消费者完成。
- 所有 `.h` 改动后重新 qmake；服务端改动以本地 `WeMeetServer/` 为权威源码同步到 VM。
- 每阶段保留旧路径和一键关闭开关，验证失败时先关闭新 flag，而不是重写或回滚主链路。
- 根据 2026-10-03 的用户决策，RTC-T1 提前于 P0 Git 冻结实施，用可归因证据辅助后续画质调优；P0 仍须独立完成人工质量验收和最终 Git 基线冻结。

## 第一版最小闭环

### 拓扑

- 一台 Windows 测试机启动 Host 和 Guest 两个测试客户端。
- 一台 Ubuntu VM 运行现有 SFU/systemd 服务。
- 默认使用 Synthetic 模式做无人值守准出；Hardware 模式验证真实摄像头、麦克风和桌面采集边界。
- 同一 VM 同一时刻只允许一个 RTC 自动测试 run。第一版由编排器按测试时间窗、会议号和日志片段给服务端产物补充 `test_run_id`，不修改业务协议。

### 10 分钟基线场景

| 时间 | Host | Guest | 主要断言 |
|---|---|---|---|
| 0～30 s | 登录、建会 | 登录、入会 | 进房成功、房间和用户归因一致 |
| 30～90 s | 发布音频 | 订阅并播放 | 首 RTP、首播放、码率、丢包、RTT、Jitter |
| 90～210 s | 保持音频并发布摄像头 | 解码并渲染 | 首解码、首渲染、FPS、卡顿 |
| 210～330 s | 增加屏幕共享 | 同时接收摄像头与屏幕 | 两类视频 SSRC/层分离、队列有界 |
| 330～390 s | 开始本地录制 | 保持订阅 | H.264 + AAC、时间戳单调、录制持续时间 |
| 390～450 s | 停止并重开摄像头两次 | 等待恢复 | 独立发布样本、IDR/NACK、恢复耗时 |
| 450～570 s | 稳态音视频与屏幕 | 稳态接收 | 卡顿占比、资源趋势、遥测丢弃数 |
| 570～600 s | 停止媒体、结束会议 | 正常离房 | 事件闭合、进程退出、房间和资源清理 |

Hardware 场景只允许 Host 使用 `cam0`，音频主观检查使用耳机。Synthetic PASS 不替代真实设备质量验收。

## 产物契约

第一版继续使用 JSON 场景，避免仅为 YAML 引入新依赖。每次运行创建独立目录：

```text
test/artifacts/rtc/<test_run_id>/
├── config.json
├── manifest.json
├── summary.json
├── metrics.csv
├── report.html
├── host/
│   ├── events.jsonl
│   ├── stats.jsonl
│   ├── process-stats.jsonl
│   ├── trace.log
│   └── recording.mp4
├── guest/
│   ├── events.jsonl
│   ├── stats.jsonl
│   ├── process-stats.jsonl
│   └── trace.log
├── server/
│   ├── events.jsonl
│   ├── stats.jsonl
│   └── journal.log
└── media/                     # 仅在对应场景启用
    ├── received-audio.wav
    └── received-video.mp4
```

- `manifest.json` 记录 Git Commit、构建类型、版本、协议版本、测试拓扑、网络档位、开始/结束时间、退出码和文件摘要。
- `summary.json` 是准出结果的机器接口，必须包含样本数、分位数、失败与超时、`missing_metrics`、Bad Case 定位和最终 `PASS/FAIL/NOT_EVALUATED`。
- `metrics.csv` 保存报告使用的规范化时间序列，不替代原始 JSONL。
- `report.html` 完全静态，不依赖网络 CDN 才能阅读。
- 测试凭据、真实 `server.env` 和未脱敏日志不得进入产物或 Git。

## 阶段计划

### RTC-T0：冻结指标与测试计划

状态：已完成。

修改范围：

- `docs/rtc-metrics-definition.md`
- `docs/rtc-test-plan.md`
- `README.md`、`AGENTS.md` 的入口导航
- `docs/PLAN.md`、`docs/STATUS.md` 的阶段摘要

完成条件：指标具备起止事件、分母、超时、单位、聚合、缺失值和归因规则；第一版拓扑、产物、实施顺序、验证和回滚边界明确。RTC-T0 不修改代码，不运行构建或媒体测试。

### RTC-T1：统一测试上下文和事件

状态：已完成。客户端测试构建、普通 Release 隔离构建、服务端普通/RtcTelemetry 构建、失败路径和完整双客户端重连闭环均已验证。

计划文件：

- 新增 `telemetry/rtc_test_context.h/.cpp`
- 新增 `telemetry/rtc_event_writer.h/.cpp`
- `WeMeetClient.pro`、`scripts/build-client.ps1`、`main.cpp`
- `automation/automation_controller.*`
- `kernel.*`、`meeting_dialog.*`
- `WeMeetServer/Kernel/kernel.*`、`WeMeetServer/Net/udp_server.*`
- 新增 `WeMeetServer/Telemetry/rtc_event_writer.h/.cpp`
- `test/run_media_smoke.ps1`

实现边界：新增 `FEATURE_RTC_TEST_TELEMETRY`；测试自动化构建启用，普通 Release 关闭。事件写入使用异步有界队列，队列满时丢弃普通记录并发出累计丢弃数。服务端先输出可按会议、用户和 SSRC 过滤的结构化事件，编排器补充 run 上下文，不新增业务协议号。

验证：普通 Release 不包含测试入口；测试构建事件字段完整；登录、进房、发布、订阅、重连和离房样本都能闭合；事件压力下媒体线程不直接刷盘。

当前验证证据：客户端 TestAutomation Release 构建通过；普通客户端在独立目录编译链接通过且编译参数不含两个测试宏，运行库直接依赖与 `--version` 启动通过；服务端普通与 `RtcTelemetry` Release 均在 dev VM 隔离目录 clean build 通过；事件字段和操作闭合单元测试通过。完整 diff 审阅后又加入断线清理/重加入串行化并重新 clean build、联调。最终 `synthetic_reconnect` 报告 `test/artifacts/media-smoke/20261004-165546-ca304682/report.md` 验证两端成功入会、客户端重连操作闭合、服务端重加入/结束关联、双方离房、缺失数值保持 `null`，以及音频/摄像头/屏幕在重连后 0.737 秒恢复。候选服务测试期间 PID 和重启计数稳定，结束后已恢复原 P0 二进制。

回滚：关闭 `FEATURE_RTC_TEST_TELEMETRY` 后恢复现有事件和媒体行为，保留现有 `FEATURE_TEST_AUTOMATION` 路径。

### RTC-T2：每 SSRC QoS 快照

状态：已完成；2026-10-06 通过最终 Fast、短基线和 10 分钟 staging 基线。

计划文件：

- `stats_collector.h/.cpp`
- `network/rtcp_manager.h/.cpp`
- `network/rtp_retrans.h/.cpp`
- `network/udp_mediator.h/.cpp`
- `audio/audio_playback.h/.cpp`
- `video/video_encoder.*`、`video/video_decoder.*`、`video/opengl_render.*`
- `WeMeetServer/Net/udp_server.*`、`WeMeetServer/Kernel/kernel.*`
- `test/server_stats.py`、新增 `test/schemas/stats-v1.schema.json`

实现边界：按 `SSRC + direction` 输出包、字节、丢包、RTT、Jitter、NACK、重传、关键帧、FPS、耗时、队列和丢弃；修正 RTCP Jitter 单位；标准 PLI 未实现时保持缺失。进程与主机资源快照并入同一时间线。

验证：确定性输入下逐秒统计能按五个 SSRC 分离；聚合前后包数和字节数可核对；缺失指标为 `null`；遥测关闭时现有 RTP/RTCP 行为不变。

当前证据：`RtcQosCollector` 在媒体线程只更新有界内存状态，按真实 `delta_seconds` 输出 `qos.jsonl`；RR 的 RTT/Jitter 使用正确单位，Simulcast 被抑制层不会被误算为丢包或卡顿。最新最终 `20261006-144054-1fecba68` 中网络丢包 P95=0、RTT P95=243.027ms、Jitter P95=17.311ms，未实现字段保持缺失；普通 staging Release 的编译参数不含 QoS 宏。

回滚：关闭遥测 flag，仅停用导出和新增计数，不移除现有 RTCP、自适应或重传路径。

### RTC-T3：首帧和卡顿

状态：已完成；真实呈现点和有效播放区间已纳入硬门禁。

计划文件：

- `automation/automation_controller.*`
- `meeting_dialog.*`
- `audio/audio_playback.*`
- `video/video_decoder.*`、`video/opengl_render.*`
- 新增 `test/analyzer/first_frame.py`、`test/analyzer/stall.py`

实现边界：分别记录首 RTP、首组帧、首解码和首渲染；音频播放、视频解码和视频渲染使用独立卡顿状态机。主动停播、Last-N 冻结和离房不能误报为网络卡顿。

验证：合成场景能产生可预测的启停和卡顿；所有 begin 样本恰好结束一次；超时进入分母并保留错误码。

当前证据：首 RTP、组帧、解码、渲染分别记录；音频播放、视频解码和 `paintGL()` 呈现使用独立状态机，Simulcast 层切换会取消被抑制层状态。最终 10 分钟首 RTP→首渲染 P95 为音频 35ms、摄像头 25ms、屏幕 12ms，最大超容忍卡顿 480.337ms（门槛 2000ms）。Windows 最小化造成的非呈现被明确识别为测试窗口条件，并由仅测试构建的整场可见性守护恢复，不降低门槛。

回滚：关闭卡顿与首帧采集，不改变播放、解码、AVSync 和 Last-N 决策。

### RTC-T9a：两客户端 MVP 报告与准出

状态：已完成；依赖 RTC-T3 的最小价值已闭合，不等待全部高级能力。

计划文件：

- 扩展 `test/media_report.py`、`test/assert_media_smoke.py`
- 新增 `test/report/build_report.py`、`test/report/report_template.html`
- 新增 `test/schemas/event-v1.schema.json`、`summary-v1.schema.json`
- 扩展 `test/run_media_smoke.ps1`、`test/run_regression.ps1`
- 新增 `test/scenarios/rtc_baseline_10m.json`

完成条件：两个客户端固定媒体运行 10 分钟，输出首帧、码率、丢包、RTT、Jitter、FPS、卡顿、CPU、内存、日志、`summary.json`、`metrics.csv` 和离线 `report.html`；缺失指标导致 `NOT_EVALUATED`，硬门槛失败导致 `FAIL`。

当前证据：`test/artifacts/media-smoke/20261006-144054-1fecba68` 运行 601.728 秒，基础媒体与全部 10 项 RTC 硬门槛 PASS；59.99 秒 H.264+AAC 录制、最多 200 条最坏 Bad Case、客户端/服务端版本与 SHA-256、服务前后 PID/重启计数均在 manifest 中可回查。该结果不替代 RTC-T9 的 30～60 分钟趋势、多人和 churn，也不替代 P1 两个不同网络客户端验收。

### RTC-T4：标准媒体输入与接收端证据

状态：已完成基础版；依赖的 MVP 报告闭环已满足。

实现结果：`synthetic_baseline` 已使用 `standard-media/v1` 确定性 PCM/QImage 和局部闪白+beep cue；测试构建保存参考/接收 PCM、PNG 抽样和逐帧时间线，统一带 `frame_id/capture_ms/arrival_ms`。音频写入采用有界队列和按秒批量落盘，图像编码使用专用线程，避免证据采集阻塞被测媒体线程。`test/fixtures/generate_media.py` 可生成短小离线参考，`test/analyzer/media_dump.py` 校验偏移、格式、帧 ID、时间线和 SSRC；缺失证据保持 `missing/not_evaluated`。

计划文件：

- 扩展 `meeting_dialog.*` 中现有 Synthetic 源
- 新增 `test/fixtures/README.md` 和确定性素材生成脚本
- 新增 `test/analyzer/media_dump.py`
- 扩展 `test/scenarios/`

实现边界：优先程序化生成短小 PCM/QImage/闪白+beep 素材，不提交大型 YUV/MP4；增加 `frame_id` 和采集时间戳；只在测试 flag 下保存接收端 PCM/YUV 或 WAV/MP4。

完成证据：dev 双客户端 `test/artifacts/media-smoke/20261006-171443-01d0cc4e/report.md` 的三路 sender/receiver dump 均完整并通过硬门禁；普通 Release 不编译采样路径。

### RTC-T5：音视频客观质量

状态：基础版已完成；RTC-T4 依赖已满足。

计划文件：

- 整理现有 `test/quality_audio_pesq.py`、`quality_video_psnr.py`、`quality_report.py`
- 新增 `test/analyzer/audio_quality.py`、`video_quality.py`
- 新增测试专用 Python 依赖清单和依赖检查

第一版硬依赖只覆盖 RMS、Peak、削波、静音、SNR、PSNR、SSIM、黑帧、重复帧和冻结；PESQ、STOI、VMAF 是可选项，缺失不阻塞基础报告生成。

实现结果：`test/analyzer/audio_quality.py`、`video_quality.py` 和 `quality_report.py` 生成 `rtc-objective-quality/v1`；音频用 FFT 在 ±120ms 内对齐并报告增益补偿 SNR 和 80ms 卡顿，视频复用既有配对链路并增加黑帧。`numpy/Pillow` 为硬依赖；PESQ/STOI/VMAF 分开报告依赖状态与指标状态，依赖存在但未运行时仍是 `not_evaluated`，不能写成通过。dev 完成证据同 RTC-T4；最新 Fast `test/artifacts/regression/20261006-171737-ff63f2e4/summary.md` 的 35 项分析/报告单测全部通过。

### RTC-T6：端到端延迟与音画同步

状态：相对音画同步基础版已完成；跨机器精确时延仍缺独立时钟映射证据，保持 `NOT_EVALUATED`。

计划文件：

- `network/rtcp_manager.*`、`video/syncer.h`
- `meeting_dialog.*`、`audio/audio_playback.*`、`video/opengl_render.*`
- 新增 `test/analyzer/av_sync.py`

完成条件：精确值和估算值字段明确分离；闪白+beep 场景输出 P50/P95/Max；跨机器时钟证据不足时不输出伪精确 E2E 时延。

实现结果：测试构建在音频实际播放出队和远端 OpenGL `paintGL()` 记录呈现证据，`av_sync.py` 比较同一发送端的音视频采集偏差与同一接收端的呈现偏差。`20261006-204733-c74f35d4` 匹配 13 个 cue，P50=-69ms、P95=38ms、范围 -71～38ms并通过 -125～45ms 初始门槛；`cross_machine_e2e_delay` 因没有同步墙钟/RTCP-NTP 证据为 `not_evaluated/null`。生产侧的远端两帧延迟由 `FEATURE_RTC_AV_PRESENTATION_DELAY` 包裹，可一键回退。

### RTC-T7：UDP 弱网

状态：注入、dry-run、异常回滚和报告接入已完成；mild/medium/severe/recovery 实跑均如实 FAIL，全档媒体准出未完成。

计划文件：

- 新增 `test/netem/apply.sh`、`cleanup.sh`、`profiles.json`
- 扩展 `test/run_media_smoke.ps1` 与场景文件
- 现有 `test/net_proxy.py` 仅保留 TCP 信令故障用途

完成条件：支持 baseline/mild/medium/severe/recovery、发布上行/接收下行/双向范围、`--dry-run`，并在正常结束、失败、超时和人工中断后清理 `tc/netem` 规则。

实现结果：五档 profile、UDP 8081 定向过滤、peer IP、ingress/egress/both、5 秒 recovery outage 均已落地；apply 在写入状态后使用 ERR trap 回滚，编排器 `finally` 再幂等清理。cleanup 在状态文件不存在时严格 no-op，不能因 apply 在接管前失败而删除正常 root qdisc；有状态清理后必须重新核对 root/ingress qdisc 与 IFB，恢复不完整会保留状态文件并把媒体报告判为 FAIL，ingress/both 也拒绝接管已有同名 IFB。dev medium 双向 dry-run 命令已核对。staging mild `20261006-213138-2eb743c5`、recovery `20261006-222602-a73a1dc8`、medium `20261007-004114-b9d93820` 和 severe `20261007-004240-ffb89c8b` 均实际完成应用和清理，服务未重启、规则与临时账号已清零；媒体因真实音频卡顿、视频降帧/冻结和 A/V 样本不足或超限判为 FAIL。这证明弱网门禁与恢复动作有效，不代表对应档位已通过。弱网质量调优和单用户 netem 隔离仍待验收。

### RTC-T8：Headless Client 与多人压力

状态：T8a 传输与生命周期基础版已完成；60 分钟失败的分段定位采集已在本地实现，等待 dev VM 恢复后编译和短场景实测；生产 codec/render Headless 未实现。

计划目录：`test/headless-client/`，独立 qmake 目标，复用协议、RTP/RTCP、编解码和状态机模块，不创建 Qt Widgets。

完成条件：支持 2/8 用户、发布/订阅数量、持续时间、媒体启停、重连、慢消费、停止 UDP 读取和异常退出；输出相同事件与 QoS 契约。现有 `stress_runner.py` 继续负责协议级压力，不冒充媒体 Headless Client。

实现结果：Python runner 使用真实 TCP 控制面和 RTP/UDP/SFU 路由，输出事件、逐秒传输 QoS、JSON/CSV/HTML。第一版总包数门禁把低层视频“发送但未被 SFU 转发”误判为通过；新分析器重放旧 30 分钟 `20261006-223159-99e8035d` 后发现 28 条视频接收路径缺失，因此撤销该长稳结论。修正为 SFU 默认高层后，dev/staging 8 用户/2 视频 120 秒控制组均形成 12 个发布流、96 条逐路径检查并 PASS。有效 staging 60 分钟 `20261007-150800-rtc60clean` 则按相同门禁真实 FAIL：12 条发送检查通过，84 条订阅接收检查均被中途零包窗切断，聚合交付率 85.6202%；服务进程未重启且测试数据精确清零。2026-10-18 已在本地增加服务端逐发布流 `recvfrom`、逐订阅端 `sendto`、socket 缓冲/错误窗口，runner CPU/RSS/句柄/调度间隔/UDP 主机错误与 `server_forward.py` 分段分析；标准 smoke/60m 场景要求该证据，遥测队列丢包直接失败。Python 定向单测已通过，但 dev VM 当前地址漂移且未运行，服务端 qmake/clean build 与 120 秒实测尚未完成，不能据此宣称根因已经确定。100 次正常 churn、50 次异常断连、5 分钟慢接收、停止 UDP 和重连仍有独立 PASS 报告，慢端以外 7 个接收者最小收包数达到中位数 99.998%。当前负载不是可解码 H.264/Opus，`decode_fps/render_fps/objective_media_quality` 始终缺失；只有传输级媒体启停已实现，生产 codec 复用仍属于 T8b。

### RTC-T9：完整准出与长稳

状态：双客户端正式 codec 链路 60 分钟、20 次有节奏服务进程/监听恢复及在房传输级恢复已完成；有效 8 用户传输长稳已执行但 FAIL，60 分钟原生 codec 多人和原生媒体跨重启未完成。

完成条件：100 次进房样本、8 人资源场景、100 次 churn、50 次客户端异常退出、20 次服务端恢复和 30～60 分钟长稳均能生成隔离报告；资源回到稳定基线，缺失指标不默认为零，一个慢接收者只影响自身。

当前结果：`20261006-233118-f82b846d` 的双客户端 dev Synthetic 连续 3,602.4 秒并通过首帧、QoS、卡顿、资源增长、录制和服务稳定性 10 项长稳门禁；旧 8 人/2 视频 30 分钟报告因 28 条视频接收路径缺失已撤销，只保留为“旧门禁会漏报”的反例；有效 8 人/2 视频 60 分钟 `20261007-150800-rtc60clean` 已按逐 SSRC 连续性门禁 FAIL，不能计为完成，必须先增加服务端转发计数、接收 socket 丢包/资源和分布式 runner 对照后复跑。T8a 已完成 100 次 churn、50 次异常退出和慢端隔离。服务重启测试中，无间隔运行在第 6 次准确暴露 systemd `StartLimitBurst=5/10s`，间隔 3 秒后 `20261006-224919-33b5c1c4` 完成 20/20 次，恢复 P95=132ms，TCP/UDP 探针全部通过；`20261006-234902-c457aab9` 又验证了新 PID 下双方重新登录/入会/订阅和重启后双向 RTP 持续收发。仍需关闭 8 用户传输 FAIL、补 60 分钟原生 codec 多人资源趋势及原生媒体跨重启恢复，才能把 RTC-T9 标为完成。

## 验证分层

| 层级 | 内容 | 目标用途 |
|---|---|---|
| Fast | 协议布局、RTP/RTCP、媒体分析单测、生产 AEC 原生门禁和 TCP 冒烟 | 每次小改快速回归 |
| RTC Baseline Synthetic | 10 分钟双客户端确定性媒体与准出 | 无人值守主门禁 |
| RTC Baseline Hardware | 真实设备、桌面和录制 | 设备边界与人工质量 |
| RTC Weak Network | UDP netem 档位和恢复 | 拥塞、重传和隔离性 |
| RTC Capacity | 8 人、慢接收者、churn | 资源有界与稳定性 |
| RTC Soak | 30～60 分钟及更长 | 泄漏和趋势退化 |

每层分别输出 `PASS`、`FAIL`、`SKIP` 或 `NOT_EVALUATED`。环境不满足使用 `SKIP`；指标尚未采集或样本不足使用 `NOT_EVALUATED`；已执行且违反硬门槛使用 `FAIL`。

## 阶段交付格式

RTC-T1 及后续每阶段交付时记录：阶段目标、修改文件、关键实现、新增指标及公式、执行命令、测试场景、实际结果、产物路径、已知限制、回滚方式和下一阶段建议。未实际运行的测试明确标记“未运行”。
