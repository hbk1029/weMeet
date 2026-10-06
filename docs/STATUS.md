# WeMeet 当前状态

更新时间：2026-10-06

## 当前阶段

工程化路线的 **P0：冻结当前可运行基线已完成**。客观画质/卡顿、静音恢复、录制、软件 AEC、物理声学闭环、最终 Full 回归、单次原子 Git 冻结，以及最终提交在 `dev`、`staging` 的重建和同步均已通过。下一阶段是 P1 公网最小闭环；腾讯云环境已经准备并通过公网 TCP/UDP 探测，但两个不同网络的 Windows 客户端媒体主流程与 30 分钟长稳尚未开始正式验收。当前分支为 `master`、HEAD 为 `1868bf608f80`；工作树包含尚未提交的 RTC-T2/T3/T9a 与发布稳定性候选，未经用户确认不提交。

当前产品范围包括注册登录、好友与私聊、会议创建/加入/退出/结束、会议聊天、主持人控制、双向音频、摄像头、屏幕共享、Last-N、弱网恢复和本地 MP4 录制。ASR、字幕和自动纪要已从源码、协议、模型及运行库中删除。TCP 仅承载信令，音频、视频和屏幕共享固定使用 RTP/RTCP over UDP；两端协议计数均为 44。

## P0 已完成并验证

| 项目 | 结果与证据 |
|---|---|
| 仓库与依赖审计 | 已记录客户端、服务端、媒体链路、依赖版本、固定容量与已知风险，见 `ARCHITECTURE.md` 和 `BUILD.md` |
| 环境配置 | 已增加 `dev`、`staging`、`prod` 三套客户端/服务端三行配置模板；构建脚本把所选配置复制到产物目录 |
| 密钥清理 | 服务端源码不再包含数据库用户名或密码；凭据来自进程环境，或权限严格为 `0600` 的 `server.env` |
| 仓库忽略规则 | 已覆盖构建目录、IDE 缓存、日志、抓包、录制、环境文件、证书和私钥；示例配置保留 |
| Windows 构建 | Qt 5.15.2 / MinGW 8.1 32 位，Debug 与 Release 均完成 qmake clean build |
| Windows 运行库封装 | 最终普通 Release 已补齐 43 个根运行库 DLL 和 19 个 Qt 插件 DLL；`WeMeetClient.exe --version` 可独立启动并嵌入当前 Git Commit |
| Ubuntu 构建 | 在现有 Ubuntu 22.04 VM 的隔离源码目录中，Debug 与 Release 均完成 qmake clean build |
| 干净 Ubuntu 复现 | 全新腾讯云 Ubuntu 22.04.5 仅用仓库脚本和随仓依赖完成安装、Debug/Release clean build、建库、启动与重启；发现并修复 GitHub 依赖和 Qt 选择器两个隐藏前置条件 |
| 产物身份 | 客户端和服务端 `--version` 输出 `0.1.0`、Git Commit、编译时间、协议版本 1 和协议数 44 |
| 配置失败路径 | 缺少数据库凭据会拒绝启动；`server.env` 权限为 `0644` 会拒绝读取；`0600` 文件会进入正常数据库认证流程 |
| 数据库凭据轮换 | 已轮换 `root@localhost` 密码；已创建 `wemeet_app@localhost`，且仅授予 `wechat_db` 的 `SELECT/INSERT/UPDATE/DELETE`；旧管理员密码登录已被拒绝 |
| 生产服务部署 | P0 Release 已部署到 systemd 服务；版本、哈希、TCP/UDP 监听、数据库初始化和双账号 TCP 业务冒烟均通过 |
| 协议布局 | Python 创建/加入/成员通知已按五个 SSRC 更新为 60/68/72 字节；3 项布局测试通过 |
| RTCP 分类 | 修复 PT 200–204 被掩码后永远无法识别的问题；针对实际 `rtp_packeter.cpp` 的测试通过 |
| TCP 业务冒烟 | 2026-10-03 在当前 VM 上完成双账号登录、建会、入会、会议聊天和清理，结果通过 |
| 自动回归分层 | 最终 Full 报告 `test/artifacts/regression/20261005-145342-28c2b77c/summary.md` 为 PASS：22 项媒体分析单测、4 项协议布局、C++ RTP/RTCP、AEC、双账号 TCP 冒烟、Hardware 与 Synthetic 全部通过 |
| 双客户端媒体自动回归 | 最终 Hardware 报告 `20261005-145401-d1cca993` 通过：摄像头高层率 100%、PSNR 44.77dB、接收 P95/最大间隔 55/141ms；屏幕 1600×1000 高层率 100%、PSNR 33.37dB、P95/最大间隔 109/190ms；两路冻结均为 0 |
| 确定性合成媒体 | 最终 Synthetic 报告 `20261005-145525-117acd58` 通过：摄像头/屏幕约 25fps，接收最大间隔 71/79ms，PSNR 35.86/48.14dB，冻结均为 0；录制 23.92 秒且含 H.264 + AAC |
| 客观画质与卡顿准出 | 测试构建保存发送参考帧、接收解码帧和逐帧时间线；PNG 压缩和 YUV→RGB 移到专用工作线程，观测本身不再阻塞主线程。分辨率、PSNR、SSIM、边缘保真、重复帧、FPS/帧间隔和冻结硬门禁均通过 |
| AEC 客观准出 | Fast 直接编译并链接生产 `AudioDsp` 与同一 SpeexDSP DLL，以确定性回声路径验证 ERLE、双讲近端保留和处理延迟；当前 ERLE 35.421 dB、相关度 0.815、近端增益 0.245、延迟 20ms，全部通过 |
| Hardware 采集/接收管线 | `FEATURE_RTC_CAPTURE_PIPELINE_V2` 下已把摄像头采集、Windows GDI 抓屏和 H.264 解码移出主线程；编码输入只保留最新帧，视频 UDP 分片约以 22.4Mbps 节拍发送并对短暂 socket 背压重试，旧路径仍可由 feature flag 回退 |
| Hardware 真实帧间隔门禁 | 发送采集端与接收解码端使用独立 FPS/P95/最大间隔门槛；最新真实设备报告的摄像头与屏幕均无 500ms 冻结，屏幕保持 1600×1000 的 16:10 高层 |
| 物理声学闭环 | 用户关闭音频增强后，`test/artifacts/acoustic-loop/20261005-123827-123e05b1/report.md` 为 PASS：143ms 声学延迟，原始相关性 -0.2871，活动/基线 RMS 3.16x，原始 RMS 门禁通过，Power ERLE 6.60dB，回声投影抑制 41.54dB；三路 WAV 和端点证据已保存 |
| RTC-T1 重连闭环 | `synthetic_reconnect` 双客户端场景通过：客户端重连和离房操作闭合，服务端记录重加入和会议结束，重连后音频/摄像头/屏幕接收均在 0.737 秒恢复；两端退出码为 0，服务 PID 和重启计数稳定 |
| 云端最小网络闭环 | `122.152.221.93:8080/TCP` 公网连接成功；12 字节 RTP 探测到达 `8081/UDP` 并按未知 SSRC 安全丢弃；临时双账号注册、登录、建会、入会、聊天和结束通过，测试数据已清空 |
| staging 客户端准备 | 2026-10-03 用 Qt 5.15.2 / MinGW 8.1 32 位完成 Release clean build，产物版本与协议数正确，运行配置为公网 `122.152.221.93`、TCP 8080、UDP 8081；`launch.ps1` 无参数启动路径已修复并成功打开两个实例 |

构建与协议测试仅出现已有的未使用参数及非平凡结构体 `memset` 警告，没有新增编译错误。

## RTC 测试体系规划状态

- 2026-10-03 已完成 RTC-T0 文档工作：`rtc-metrics-definition.md` 冻结事件、指标、缺失值、聚合与初始准出语义；`rtc-test-plan.md` 固定两客户端最小闭环、产物契约、阶段顺序、验证和回滚边界。
- 项目导航已从 `AGENTS.md`、`README.md` 和 `PLAN.md` 接入两份文档。RTC-T0 只修改文档，没有修改业务代码、构建入口、协议或部署。
- 根据“先建立证据、再调画质”的决策，RTC-T1 已提前完成开发：客户端新增统一测试上下文和异步有界 JSONL 写入器，实际 RTP 发送/接收回调闭合发布与订阅事件；服务端新增可选结构化事件写入器，并在入会、SSRC 注册、订阅、首包转发和离房处埋点。客户端仅在 `FEATURE_TEST_AUTOMATION` 构建中启用 `FEATURE_RTC_TEST_TELEMETRY`，服务端由 `RtcTelemetry` 构建变体显式启用，未新增协议号或 TCP 媒体路径。
- RTC-T1 已完成联调验收：媒体报告与协议单元测试共 9 项通过；TestAutomation Release 和不含测试宏的普通 Release 均完成 qmake/编译/链接，普通验证目录已补齐 41 个根运行库 DLL 和 19 个 Qt 插件 DLL，直接依赖检查与 `--version` 启动通过；dev VM 隔离目录中的服务端普通/RtcTelemetry Release clean build 均通过。
- 双客户端 `synthetic_reconnect` 在临时 dev 遥测候选服务上通过；完整 diff 审阅发现并修复旧连接清理与新连接重加入的线程竞态后，又重新完成普通/RtcTelemetry clean build和端到端验收，最终报告位于 `test/artifacts/media-smoke/20261004-165546-ca304682/report.md`。客户端 `reconnect_begin/reconnect_success`、双方离房、服务端 `server_rejoin_success/server_meeting_ended` 全部闭合；音频、摄像头、屏幕在重连后 0.737 秒恢复，缺失数值字段保持 `null`，服务端 PID `11462`、`NRestarts=51` 在测试前后未变化。验收后已恢复原 P0 服务端二进制并删除远端临时构建目录。
- 2026-10-03 的 Fast 失败报告 `test/artifacts/regression/20261003-233730-5cfa4c63/summary.md` 根因不是账号失效，而是 TCP 冒烟继承了 `release/server.conf` 并误连数据库为空的 staging。`run_regression.ps1 -Profile` 现会显式传入对应配置；使用仅进程可见的 dev 凭据复跑后全部通过。恢复原 P0 服务端后再次复跑仍为 PASS，最终报告位于 `test/artifacts/regression/20261004-165032-9d8ea222/summary.md`。
- 冻结前文件清单和完整 diff 已审阅，并按用户确认形成单次原子提交：共 129 个路径，其中 8 个为已确认的 ASR 源码/旧设计文档删除；未发现私钥或长期真实密码。测试生成的 `test/__pycache__/weemeet_proto.cpython-314.pyc` 已恢复，没有进入提交。
- 本轮运行了云端服务端依赖安装、Debug/Release 构建、systemd 重启、公网 TCP/UDP 与双账号信令冒烟，并重新完成 Windows staging Release clean build 和双实例启动。2026-10-04 用户已反馈一轮人工媒体质量结果，详见下节。

## 2026-10-06 RTC-T2/T3/T9a 与 staging 自动预验收

- RTC-T2 已形成测试构建专用的 `RtcQosCollector`：按 `SSRC + direction` 输出逐窗 RTP 包/字节/码率、网络丢包、RTT、Jitter、乱序/重复、NACK/重传/IDR、编解码/渲染 FPS、音频 FIFO、队列与解码丢弃。尚未实现的 PLI、完整 Jitter Buffer、SFU 下行队列等字段保持 `null + missing`，不写成 `0`。普通 Release 不编译该采集器。
- RTC-T3 已闭合首 RTP、首组帧、首解码、首渲染以及音频播放、视频解码、视频呈现卡顿事件；Simulcast 层切换会取消被抑制层的卡顿状态，主动停播与会话结束按有效播放区间闭合。测试窗口最小化会使 Windows 停止调度 `QOpenGLWidget::paintGL()`，TestAutomation 现会持续检查接收窗口的 `visible/minimized/exposed` 状态并恢复；该守护不进入普通客户端。
- 接收低延迟路径继续使用 `FEATURE_RTC_CAPTURE_PIPELINE_V2`：解码线程只把最新 YUV 帧交给 GUI，OpenGL 纹理上传发生在已有上下文的 `paintGL()`；录制合成从 GUI 定时器移到 recorder 线程，并采用至多一个待执行合成任务、布局快照 latest-frame-wins，编码变慢时不积累无界 1280×720 图像。AVSync 调用点已传入真实视频 SSRC，并在 `FEATURE_RTCP_TIMING_FIXES` 下直接比较同一发送端会议采集时钟的音频/视频 `captureMs`；连续校正最多 500ms，无法收敛时优先恢复视频活性，关闭开关仍保留旧路径。
- 最新 staging 短基线 `test/artifacts/media-smoke/20261006-150147-2b841edd/report.md` 为 PASS：新录制队列下摄像头和屏幕清晰度/流畅度、音频静音恢复及 H.264 + AAC 录制全部通过，服务状态前后稳定；该轮还端到端验证了 profile 与产物三行配置核对、动态端口监听检查及 manifest 实际端点/端口写入。此前 `20261006-132342-2d945ed5` 的 73.182 秒呈现停顿和中止的 `20261006-135655-421d3e7f` 均被证据定位为测试接收窗口最小化/未暴露，而不是 RTP、组帧或解码中断；没有降低 2 秒硬门槛。
- RTC-T9a 最新最终报告 `test/artifacts/media-smoke/20261006-144054-1fecba68/report.html` / `summary.json` / `metrics.csv` 为 PASS：持续 601.728 秒；音频/摄像头/屏幕连续媒体窗为 601/596/591（接收 600/595/590）；首 RTP 到首渲染 P95 为 65/29/12ms；网络丢包 P95 为 0，RTT P95 243.027ms，Jitter P95 17.311ms，最大卡顿 91.763ms，CPU 峰值 4.111%，两端最坏首尾 RSS 增长 221,921,280 字节，均通过配置硬门槛。59.99 秒录制为 H.264 + AAC；测试客户端 SHA-256 为 `ed86b62855b01e1ac1963b1f5a81d7cd7486c467548a149f4360ff4326d63df5`。服务 PID `874973`、`NRestarts=0`、版本和 SHA-256 `56778f3ab73137527c445164ab8dac7fa7625fb1090bfa69e2fecd41c201784d` 前后不变。
- 该 RSS 数值从两个进程刚创建、尚未初始化的 4,227,072 字节样本开始计算，因此是保守的生命周期首尾差，不等同于 10 分钟线性泄漏；Host 峰值 284,327,936 字节、结束后回落到 119,144,448 字节，Guest 峰值 237,207,552 字节、结束时 226,148,352 字节。完整 30～60 分钟趋势仍属于 RTC-T9/P1 后续长稳，不能由本轮 10 分钟替代。
- 最新 Fast 报告 `test/artifacts/regression/20261006-151819-4040bfaf/summary.md` 为 PASS：29 项 Python、5 项协议布局、生产 C++ RTP/RTCP、生产 AudioDsp/SpeexDSP、双账号公网业务冒烟和 32 轮 TCP 连接复用全部通过；一次性账号、会议和成员数据已清零。提交前的本地权威服务端源码还在 staging `/tmp` 隔离目录完成普通 Release clean build，版本标记为 `precommit_review`，SHA-256 为 `6c3059257e15c6eec41efcb7275d0e9e87ef60022998cd995c1a0923f3171624`；该隔离产物未替换常驻服务。
- 最新 T9a 的 `config.json`、`manifest.json`、`summary.json` 以及 Host/Guest 的全部事件和 QoS JSONL 共 11,521 个文档，已逐个通过仓库内 Draft 2020-12 schema 校验；缺少任一角色资源历史时，RSS 增长与稳定时长门禁会保持 `NOT_EVALUATED`，对应正反单元测试已进入 Fast。
- P2 预备性加固已在 feature flag 下实现：TCP listener 可启用 `SO_REUSEADDR`，连接关闭和 fd 复用时清理分帧/发送状态；摄像头与屏幕按各自 RTCP 状态独立选 Simulcast 层；RTP 默认 MTU 降到 1200，并用每 SSRC、每 timestamp 的有界 FU-A 乱序重组。staging 候选已完成普通/遥测服务端 clean build、部署备份和上述 32 轮连接复用验证，但自动发布、健康检查、备份恢复和上一版本回滚尚未整套实测，因此 P2 仍不能标为完成。
- 自动运行累计产生的 54 个 `codexrtc_` staging 用户和 27 个测试会议均已清理；后续各批按测试事件关联出的精确用户 ID、会议 ID 和会议号先只读核验，再在各自事务中删除，用户、会议和成员剩余均为 0。`server.env` 仍为 `0600`，清理前后服务 PID/重启计数不变；所有账号密码仅存在于测试进程环境。
- 本轮是同一台 Windows 主机的两个客户端连接公网 staging SFU，只完成 staging 自动预验收和 RTC-T9a 最小门禁；它不冒充 P1 的两个不同网络客户端，也不替代 30 分钟长稳和真实跨网络主观音视频确认。

## 2026-10-04 人工媒体质量结果

| 检查项 | 结果 | 用户观察 |
|---|---|---|
| 双向人声/回声 | FAIL | 存在回音；测试时是否全程使用耳机尚待确认 |
| 静音与恢复 | NOT_EVALUATED | 本轮未反馈，不写成通过或失败 |
| 接收端摄像头流畅度 | FAIL | 接收端摄像头存在卡顿 |
| 接收端屏幕共享清晰度 | FAIL | 接收端屏幕共享模糊 |
| 接收端屏幕共享流畅度 | FAIL | 接收端屏幕共享存在卡顿 |
| 录制音画同步 | PASS | 用户确认录制音画同步 |

该表保留用户对旧候选的真实观察，不能被后续自动测试覆写。后续已用客观画质/帧间隔门禁关闭模糊与卡顿缺陷，并在用户关闭音频增强后用真实扬声器、麦克风和生产 `AudioDsp` 完成物理声学闭环；最终结果见本节末尾及 P0 汇总表。

### 媒体质量缺陷定位与候选修复

- 手工测试现场 trace（`C:\temp\wemeet_trace_30220.log` / `wemeet_trace_1656.log`）确认：接收端起初收到 1280×720 屏幕高层，约 3 秒后切换到 640×360，并在后续约 4 分钟持续使用低层；屏幕模糊不是主观误差。
- 根因一是服务端 RTCP RR 字段偏移错误：旧代码把 report block 的 jitter 字节当作 fraction lost，把 LSR 当作 jitter，并且没有把 RTP timestamp 单位换算为毫秒，导致健康网络也可能误降层。
- 根因二是客户端把 bitrate 为 0 的音频 SSRC 注册成可调摄像头流；同一份 RR 在一个 RTCP tick 内又可被循环消费多次，因此日志出现音频 SSRC 连续把摄像头高层码率打到 100kbps。低/高层 SSRC 的调码决定也都错误地只修改高层编码器。
- 已用 `FEATURE_RTC_MEDIA_QUALITY_FIXES` 包裹候选修复：服务端按 RFC 3550 的 `+4` fraction lost、`+12` jitter 读取 report block，并按音频 48kHz/视频 90kHz 换算毫秒；客户端跳过不可调的音频 SSRC，一份 RR 只产生一次 AIMD 决策，并按真实 SSRC 修改对应媒体层。关闭该宏可回到旧路径。
- 重新 qmake 后，普通客户端 Release、TestAutomation Release、服务端普通/RtcTelemetry Release 均 clean build 通过；协议/媒体报告 Python 测试 10 项、Fast 内的 6 项媒体报告测试、4 项布局测试和扩展后的 C++ RTP/RTCP 测试通过。Fast 的 TCP 冒烟因本轮未注入持久测试凭据按契约 SKIP，不写成 PASS。
- dev 候选上的 Synthetic 双客户端基线通过，报告为 `test/artifacts/media-smoke/20261004-224958-abaa858e/report.md`：音频 50/49、摄像头 32/32、屏幕 32/32，摄像头恢复 0.924 秒，录制 23.92 秒且含 H.264 + AAC；服务 PID `13401`、`NRestarts=66` 在测试前后不变。接收端 trace 的 30 个屏幕采样点全部为 1280×720，码率调整只命中 camera-high/screen-high SSRC，没有命中音频 SSRC。
- 已增加仅在 `FEATURE_RTC_MEDIA_QUALITY_ANALYSIS` 测试构建启用的客观质量采样：发送端每秒保存一帧无损 PNG 参考，接收端保存同 `captureMs` 解码帧；每一解码帧只记录轻量时间线，避免采样本身制造卡顿。普通 Release clean build 的编译参数不含该宏。
- `test/media_quality.py` 现自动计算实际分辨率、原始与固定色偏补偿 PSNR、SSIM、边缘保真、重复采样、有效 FPS、P95/最大帧间隔和 500ms 冻结；低分辨率、同分辨率高斯模糊和人工冻结负例均会按预期 FAIL。Python/布局/报告共 15 项测试通过。
- 真实双客户端报告 `test/artifacts/media-smoke/20261004-232614-8183a9dd/report.md` 为 PASS：摄像头 640×480 高层率 100%，偏色补偿 PSNR 32.17dB、SSIM 0.968、边缘保真 0.824、24.63 FPS、P95 78ms、最大间隔 149ms、500ms 冻结 0；屏幕 1280×720 高层率 100%，偏色补偿 PSNR 30.04dB、SSIM 0.986、边缘保真 0.845、24.73 FPS、P95 82ms、最大间隔 156ms、500ms 冻结 0。服务 PID `13401`、`NRestarts=66` 前后稳定。
- 首次编排的客户端和媒体运行成功，但 PowerShell 在读取已退出进程的 `ExitCode` 时出现空值、服务快照还可能带 UTF-8 BOM，导致断言命令缺参；两处入口已修复，现有真实产物重放后整体 PASS。尝试重新注册第二组账号时服务端响应超时，未启动客户端；没有把它写成媒体失败，也没有从日志恢复凭据绕过限制。
- 注册超时排查曾发现服务端旧日志输出注册明文密码；本地权威源码已移除密码字段，隔离候选二进制字符串检查不存在 `pass:` 标记。第一次替换因远端 `sudo systemctl stop` 需要交互式密码而在停止前中止，没有改变当时的 live 服务；后续已随当前质量候选完成部署，并以随机一次性账号运行最终 Full，账号及会议数据在测试结束后清理。
- 已新增 `test/audio_dsp_test.cpp` 原生 AEC 门禁，使用生产 `audio/audio_dsp.cpp`、同一 SpeexDSP 动态库和 48kHz/20ms 帧：两帧声卡延迟加短房间响应下，收敛后 ERLE 为 35.421dB；双讲近端相关度 0.815、估计增益 0.245，处理延迟 20ms，均超过 10dB、0.75、0.20 的门槛。该测试验证软件 AEC 核心与播放参考队列，不冒充真实声学环境试听。
- AEC 门禁已接入 Fast，最新报告 `test/artifacts/regression/20261005-000606-2c24f456/summary.md` 中 14 项媒体分析、协议布局、RTP/RTCP 与 AEC 均 PASS，并保存 ERLE/双讲/延迟数值；因本次未注入四个测试账号环境变量，TCP 冒烟为 SKIP，整体按契约为 SKIP，不写成全量 PASS。Speex 固定写到 stderr 的 VAD/首帧提示由编排器保留为 warning，不再在退出码为 0 时误判为失败。
- 非重连基线现会在第 32 秒停发音频、第 36 秒恢复，报告要求 1 秒传播余量后发送/接收端各至少两个零包窗口且恢复时延不超过 5 秒；“正常静音恢复”和“接收端持续漏包”正反单元测试均通过，TestAutomation Release 重新 qmake clean build 通过。随后使用只存在于当前进程的随机一次性账号完成 dev TCP 冒烟和新版 Synthetic 双客户端验收；账号只以 BCrypt 哈希写入 dev 数据库，测试结束后相关用户、会议与成员数据已删除，明文未写入仓库、报告或服务端日志。
- 最新完整 Synthetic 报告 `test/artifacts/media-smoke/20261005-002546-a3bc1dc6/report.md` 为 PASS：摄像头 640×480 高层率 100%、偏色补偿 PSNR 32.16dB、SSIM 0.968、边缘保真 0.824、23.97 FPS、P95 90ms、最大间隔 243ms、冻结 0；屏幕 1280×720 高层率 100%、偏色补偿 PSNR 30.04dB、SSIM 0.986、边缘保真 0.845、23.38 FPS、P95 100ms、最大间隔 226ms、冻结 0。静音持续 3.994 秒，发送/接收端传播余量后的三个窗口均为零包，恢复分别为 0.482/0.877 秒；摄像头恢复 0.843 秒，23.88 秒录制包含 H.264 + AAC。服务 PID `13401`、`NRestarts=66` 前后不变。
- 首次同场景运行的业务与媒体断言已经通过，但 PowerShell 对两个已退出进程返回 `ExitCode=-1`，使编排总结果误报 FAIL；入口现仅在 PID 已消失时用持久化 `scenario_complete.exit_code` 补证，PID 仍运行时禁止降级。修复后的完整重跑直接 PASS，不是只重放旧产物。
- 已用 `FEATURE_RTC_CAPTURE_PIPELINE_V2` 实现并保留旧路径：摄像头在独立线程以 DShow/MJPEG、640×480、驱动缓冲 1 采集，启停不再等待驱动阻塞主线程；屏幕在 Windows GDI 工作线程采集并保持物理宽高比，高层限制在 1600×1000、低层为一半尺寸；Simulcast 输入采用 latest-frame-wins，预览降频；每个 H.264 解码器使用独立工作线程，`QUdpSocket::readyRead` 只负责及时排空、重组和投递完整访问单元；视频 RTP 分片使用累计时间额度按约 22.4Mbps、每次最多 2 包发送，短暂 socket 背压保留队首重试，音频与 RTCP 仍立即发送。v2 在 bind 后请求 8MiB socket 缓冲并记录操作系统实际值。
- Hardware 报告 `test/artifacts/media-smoke/20261005-015007-5ccad3c4/report.md` 通过新的发送/接收双门禁。摄像头高层率 100%，发送 16.681fps、P95 65ms、最大 68ms，接收 16.633fps、P95 154ms、最大 244ms；屏幕高层为 1600×1000 且占比 100%，发送 14.545fps、P95 104ms、最大 176ms，接收 14.172fps、P95 180ms、最大 237ms；两者 500ms 冻结均为 0。静音后发送/接收恢复为 0.669/0.074 秒，摄像头恢复 2.041 秒，24 秒录制含 H.264 + AAC，服务 PID `13401`、`NRestarts=66` 前后稳定。
- `test/media_quality.py` 与 `assert_media_smoke.py` 已分别接收发送端和接收端 cadence 阈值；Hardware 门槛为摄像头发送 16fps/80ms/100ms、接收 16fps/180ms/250ms，屏幕发送 14fps/120ms/200ms、接收 14fps/200ms/300ms。22 项 Python 单元测试（含已知声学延迟、耦合/不耦合、瞬态耦合和 UTF-16 端点日志解析正反例）通过。
- 最新 Synthetic 报告 `test/artifacts/media-smoke/20261005-110657-3d6cda48/report.md` 为 PASS：摄像头和屏幕高层率均 100%，发送/接收约 25fps，接收最大间隔分别 74/80ms，500ms 冻结均为 0；静音发送/接收恢复 0.618/0.996 秒，摄像头恢复 0.975 秒，23.92 秒录制含 H.264 + AAC。一次性账号只存在于进程环境，测试后用户/会议/成员数据已清理；服务 PID/重启次数未变化。
- 回归编排现用隔离 PowerShell 进程执行 clean build，并按退出码判断；编译器 stderr warning 会保存为 `build.stderr.log`，不再被 `ErrorActionPreference=Stop` 误判为构建失败。Media 入口还会在启动前拒绝不符合产品 8～16 字符规则的测试密码。
- 物理声学闭环入口为 `test/run_acoustic_loop.ps1`，直接使用 SDL 播放/采集设备和生产 `AudioDsp`，保存 `reference.wav`、`mic_raw.wav`、`mic_processed.wav` 并自动估计声学延迟、耦合、相关性与抑制。首次真实运行 `test/artifacts/acoustic-loop/20261005-105729-932d781a/report.md` 捕获 382080 个样本、回调尺寸错误 0，但原始麦克风 RMS 33.41、测试段/基线 0.78x、参考相关性 0.0372，因此保持 `NOT_EVALUATED`。随后探测改为约 -19dBFS 的确定性人声频带变频多音，并以 1 秒滑窗选择真实耦合段；正反单元测试通过，耦合阈值没有降低。
- 第二次外放运行 `test/artifacts/acoustic-loop/20261005-112922-13ff540e/report.md` 仍为 `NOT_EVALUATED`：SDL 只枚举到 `扬声器 (Realtek(R) Audio)` 与 `麦克风 (Realtek(R) Audio)` 各一个端点，参考 RMS 3121、峰值 10970，但原始麦克风整段 RMS 仅 1.15、峰值 11，最强 1 秒窗口相关性 0.0569、RMS 1.26，未形成可评价的声学耦合。无耦合时 ERLE 与投影抑制按契约写为 `null`/`not evaluated`，不再输出无意义的极大 dB 数。生产 AEC 合成门禁仍独立通过（ERLE 35.421dB），两者不能互相替代。
- 已补充带三声提示音的纯输入校准。`test/artifacts/audio-input-calibration/20261005-115601-f7d1d869/report.md` 中默认麦克风为 active、未静音、输入音量 90.6%，用户说话时原始峰值 16489、RMS 764.56，校准 PASS，排除了 SDL 打开了空设备或应用采集链路无声。最新物理闭环 `test/artifacts/acoustic-loop/20261005-120112-1ccd7059/report.md` 同时证明默认扬声器 active、未静音、系统音量 53%，探针播放时 Core Audio 实时峰值 43.96%；但原始麦克风整段峰值仅 102、RMS 2.76，仍为 `NOT_EVALUATED`。据此以高于 95% 置信度判定当前设备/驱动路径没有足够声学耦合，而不是播放器、麦克风或 WeMeet 采集线程失败；具体是耳机物理隔离还是 Realtek 上游抑制仍不能仅靠应用 PCM 区分。
- 用户切换外放后，标准探针报告 `test/artifacts/acoustic-loop/20261005-120951-e67f5e16/report.md` 的原始峰值升至 894、最强窗口相关性 0.1167、RMS 96.99，相关性和 RMS 两项门槛通过，但启动期噪声使活动/基线仅 1.10x，仍为 `NOT_EVALUATED`。诊断性提高 4.3dB 后，`test/artifacts/acoustic-loop/20261005-121308-e78b52ce/report.md` 的输出实时峰值从 40.01% 升至 54.61%，原始麦克风整段 RMS 却从 60.46 降到 8.15、相关性降到 0.0714；这组反向响应证明声卡上游自适应处理在应用采集前压制了外放探针。探针已恢复较安全的约 -19dBFS 标准值，不继续靠增加音量追求 PASS。
- 用户关闭音频增强后，物理闭环 `test/artifacts/acoustic-loop/20261005-123827-123e05b1/report.md` 得到可靠耦合并 PASS：声学延迟 143ms，原始相关性 -0.2871，活动/基线 RMS 3.16x，三个耦合门槛均通过；Power ERLE 6.60dB，回声投影抑制 41.54dB，处理后相关性绝对值降至 0.0051。三路 WAV 与端点证据均已保留，不再依赖主观回声判断。
- 最终缺陷收敛还修复了 H.264 强制 IDR 后帧类型未复位造成的全 I 帧、H.264 limited-range YUV 被按 full-range 显示造成的固定色阶损失、摄像头重启时 AVSync 连续请求 IDR、测试 PNG/YUV 转换阻塞被测线程，以及 SFU 用陈旧/未选层 RR 推进连续升降层计数。高层改用 Main profile 与 1/3 秒 VBV，摄像头/屏幕高层码率为 7/6Mbps；所有改动均位于既有 feature flag 下并保留旧路径。
- 最终 Full 报告 `test/artifacts/regression/20261005-145342-28c2b77c/summary.md` 为 PASS；其中 Hardware `20261005-145401-d1cca993` 与 Synthetic `20261005-145525-117acd58` 均通过清晰度、双端真实帧间隔、冻结、静音恢复、摄像头恢复和 H.264 + AAC 录制门禁。最终运行使用随机一次性账号，清理结果为 `P0_EPHEMERAL_ACCOUNTS=CLEANED`。
- Git 冻结后的 Fast 报告 `test/artifacts/regression/20261005-231514-35da91ba/summary.md` 为 PASS：22 项媒体分析单测、4 项协议布局、C++ RTP/RTCP、生产 AEC 与双账号 TCP 冒烟全部通过；随机一次性账号及会议数据已在 `finally` 中清理。
- 第一次从 Git 提交直接生成服务端归档时发现 Windows 导出的 `.sh` 为 CRLF，Ubuntu 在 `set -o pipefail` 处拒绝执行；已增加 `.gitattributes` 强制 `*.sh` 使用 LF。重新从提交生成的归档前 24 字节确认只有 `0a` 换行，普通/RtcTelemetry Release 均由该归档 clean build 通过，不依赖远端 `dos2unix` 修正。
- 客观证据现已代替日常人工判断屏幕清晰度、摄像头/屏幕卡顿、静音恢复、软件 AEC 和物理回声；P0 的媒体、声学、Git 冻结以及 `dev`、`staging` 最终提交同步退出项全部通过。

## 当前部署现场

- `dev` VM：`hbk@192.168.0.103`，工作目录 `/home/hbk/Desktop/QtSave/WeMeetServer`。当前常驻普通 Release 由 systemd 托管，PID `36903`、`NRestarts=1`、版本 `git=1868bf608f80`，SHA-256 为 `98d48c869b19ed6e8dc5a247f1d71a9ffe00bd3b0c13c3eb14739e2f0f92410e`；TCP `192.168.0.103:8080`、UDP `0.0.0.0:8081` 正常监听。替换前二进制保存在 `/home/hbk/Desktop/QtSave/WeMeetServer/WeMeetServer.pre-final-7d95247f28aa`；数据库账号、三行 `server.conf` 和 `0600 server.env` 未改动。
- `staging` 云主机：腾讯云上海二区实例 `ins-rzizxyp9`，4 核 8 GiB、Ubuntu 22.04.5、60 GiB 系统盘、30 Mbps 按流量计费；公网 `122.152.221.93`，私网 `172.17.0.9`。
- 云端源码工作目录 `/home/ubuntu/wemeet-src`；当前 systemd 常驻的是 2026-10-06 的发布稳定性候选，版本 `git=1868bf608f80_dirty`、SHA-256 `56778f3ab73137527c445164ab8dac7fa7625fb1090bfa69e2fecd41c201784d`。它仍明确标记为 dirty 候选，不能冒充最终 Git 提交态；原 P0 `1868bf608f80` 产物和更早版本备份仍保留可回滚。
- 最近稳定性核验 PID 为 `874973`、`NRestarts=0`、systemd `active/running`；TCP 监听 `172.17.0.9:8080`，UDP 监听 `0.0.0.0:8081`，`server.env` 权限保持 `0600`。监听端已启用 `SO_REUSEADDR`，10 分钟媒体场景和后续 Fast 回归前后未发生服务重启；最终 Git 提交态部署仍需按用户确认的顺序完成。
- 2026-10-05 从当前 Windows 主机复核 staging 公网 TCP 8080 可达；向公网 UDP 8081 发送 4 个 PT=96、SSRC=`305419896` 的低速 RTP 探测包，服务端 PID `702693` 的 journal 逐包记录并按未知 SSRC 安全丢弃，证明公网 UDP 路径和最终进程闭合。
- 云端 MySQL 8.0.46 使用本地 socket 管理；`wemeet_app@localhost` 只有 `wechat_db` 的 `SELECT/INSERT/UPDATE/DELETE`，`server.env` 为 `0600`。数据库结构来自 `WeMeetServer/schema.sql`，公网冒烟数据已清理，当前用户、会议和成员表均为空。
- 腾讯云安全组和 Ubuntu UFW 都只放行 SSH、TCP 8080 与 UDP 8081；MySQL 3306 未开放。SSH 使用密钥 `wemeet_p1_shanghai_key`，未启用长期 root 密码登录。

## P0 退出结论

1. 画质、卡顿、静音恢复、录制、软件 AEC、物理声学与最终 Full 自动回归均已通过；最新证据为 `test/artifacts/regression/20261005-145342-28c2b77c/summary.md`、Hardware `test/artifacts/media-smoke/20261005-145401-d1cca993/report.md`、Synthetic `test/artifacts/media-smoke/20261005-145525-117acd58/report.md` 和物理声学 `test/artifacts/acoustic-loop/20261005-123827-123e05b1/report.md`。该退出项已关闭。
2. 完整 diff、8 个删除路径、生成物和敏感文件风险已经审阅，用户已确认单次原子提交；`.pyc` 已排除，最终 HEAD 的客户端与服务端已重建并同步 `dev`。
3. staging SSH 授权已恢复；同一最终提交已在云主机隔离 clean build、原子部署并核验版本、哈希、systemd、TCP 监听和公网 UDP 收包。该退出项已关闭。

P0 已满足退出条件。下一步可进入 P1 正式验收，但环境准备不能写成 P1 媒体主流程已经通过。

## 已发现、后续阶段处理的风险

- **P3 身份与输入安全**：服务端尚未建立登录 Session，业务包中的 `userId`、会议权限和 SSRC 仍缺少统一的连接身份绑定；TCP 包长和固定数组写入也需要系统性边界校验。
- **P4 资源有界**：慢连接发送缓存、房间转发和部分队列尚未形成统一上限、丢弃策略与指标；Last-N 当前主要限制客户端解码，服务端订阅边界仍需复核。
- **媒体一致性**：AVSync 已从解码、同步到渲染传入真实视频 SSRC，并按视频层独立归因；同一发布者的音视频相对同步直接使用共享 `captureMs`，但完整 RTCP/NTP 跨发布者绝对时间映射仍是部分接入。v2 编码器初值与两人会议策略已经统一为摄像头 500kbps/7Mbps、屏幕 1Mbps/6Mbps；运行期 `VideoEncoder::slot_setBitrate()` 直接修改已打开的 FFmpeg codec context，动态码率是否被当前 x264 封装即时采纳仍缺少编码输出码率证据。
- **服务端连接复用**：fd 半包状态清理、旧 I/O 任务未退出时拒绝复用以及 32 轮快速复用门禁已经实现并通过；更强的 connection generation/session 绑定仍应在 P3/P4 完成，以从类型层面阻止未来新增异步任务误操作复用后的 fd。
- **可观测性**：客户端诊断日志仍固定写到 `C:\temp`；服务端还没有 P2 所需的结构化日志、健康检查、发布回滚和备份恢复流程。
- **界面性能**：会议聊天仍由 `QTextBrowser` 累积 HTML，长会话需要改为有界列表模型。

这些问题已经登记，不在 P0 中扩大修改范围。详细阶段与验证条件见 `PLAN.md`。
