# WeMeet 当前状态

更新时间：2026-12-19

## 当前阶段

工程化路线的 **P0：冻结当前可运行基线已完成**。客观画质/卡顿、静音恢复、录制、软件 AEC、物理声学闭环、最终 Full 回归、单次原子 Git 冻结，以及最终提交在 `dev`、`staging` 的重建和同步均已通过。下一阶段是 P1 公网最小闭环；腾讯云环境已经准备并通过公网 TCP/UDP 探测，但用户当前没有第二台 Windows，两个不同网络的客户端媒体主流程与 30 分钟长稳因此保持阻塞，不能用同机双进程冒充通过。2026-10-23 至 2026-10-24 的同机公网压测已得到当前基线 PASS、medium 弱网 FAIL、10 人传输连续性 FAIL，以及 24 小时 10 人/2 视频 Headless 长稳因云主机失联在 6 小时 16 分 50 秒提前 FAIL。2026-12-19 用户授权将当前 RTC-T4～T9 自动化候选及客户端管线重构提交至现有 GitHub 仓库 `hbk1029/weMeet` 的 `master` 分支，供另一台 Mac 克隆接续；实际提交号以 Git 为准。

当前产品范围包括注册登录、好友与私聊、会议创建/加入/退出/结束、会议聊天、主持人控制、双向音频、摄像头、屏幕共享、Last-N、弱网恢复和本地 MP4 录制。ASR、字幕和自动纪要已从源码、协议、模型及运行库中删除。TCP 仅承载信令，音频、视频和屏幕共享固定使用 RTP/RTCP over UDP；两端协议计数均为 44。

## GitHub 源码交接（2026-12-19）

客户端根目录与 `WeMeetServer/` 同属一个仓库，随同测试、部署脚本和项目文档交接。已取消跟踪本机 `.qmake.stash`、服务端 `.qmake.stash` 与 Python 字节码缓存，并补充 macOS 元数据忽略规则。运行环境凭据、密钥、编译产物和测试 artifacts 继续留在本机。

2026-12-19 提交前复测通过：`pipeline_test` 五组、`rtp_packeter_test`、协议布局 6 项及本地 Python 单测 62 项。此次未重新执行完整客户端构建、真实设备、双客户端公网或服务端部署验收；完整 Release 构建证据仍为下方 2026-10-31 的结果。

Mac 克隆命令及平台边界见 README：当前支持源码接续，Windows 客户端原生 macOS 构建尚未适配；服务端仍以 Ubuntu 为验证平台。此次上传不改变已有公网压测 FAIL、媒体待验收和未实现功能的结论，也不代表重新部署了云端服务。

## 当前管线重构（2026-10-31）

结构改造已实现并通过本地验证，尚未完成重构版本的双客户端真实媒体验收。当前目录为 `audio/`、`video/`、`sync/`、`network/rtp/`、`network/rtcp/`、`recording/`；最新类与调用链见 `ARCHITECTURE.md`。

- 删除 NetMediator 共享虚接口与旧命名兼容入口；TcpClient 处理信令，UdpClient 处理数据报，RtpClient 管理打包/重组、SSRC 路由和序列号，RtpPacer 持有原有 4096 包有界视频队列。
- AVSync 统一管理超前暂存和两帧呈现余量；摄像头创建与 Last-N 恢复共用解码输出连接；VideoFrame 保留原始 SSRC/时间戳。renderer 只保留最新待上传帧。
- FEATURE_RTC_PER_STREAM_SYNC 默认使用匹配发送者的音频播放时钟；100ms 无播放进展后绕过同步。重连、成员退出、冻结和退会清理对应状态；独立复审提出的陈旧时钟和旧帧残留问题已修复并定向复核。
- `first_rtp_sent` 在实际 UDP 写成功后触发；Pacer 入队和空载 RTP 探测不算发送成功。媒体协议、端口、服务端源码未因本次重构变更。

| 验证 | 实际结果 | 证据 |
|---|---|---|
| 普通 Release / TestAutomation Release | 两者均执行 qmake 后构建成功；依赖审计分别 62/61 个 EXE/DLL，未解析导入均为 0 | `test/artifacts/refactor-final/build-release-recheck.log`、`build-release-testautomation-recheck.log` |
| 原生管线回环 | TCP 分帧、UDP/RTP、Pacer、AVSync、合成播放时钟五组 PASS | `test/artifacts/refactor-final/pipeline-test.log`；可重跑 `test/run_cpp_test.ps1 -Name pipeline_test` |
| 原生 RTP/RTCP | PASS | `test/artifacts/refactor-final/rtp-packeter-test.log` |
| Python | 协议布局 6 项、本地分析/自动化 62 项全部 PASS | `test/artifacts/refactor-final/protocol-layout.log`、`python-local-unittests.log` |
| 双客户端真实媒体、公网、多用户、录制 | 本轮未执行；不能沿用旧版本 PASS 作为新版本验收 | 按 PLAN 的定向回归继续 |

首次最终构建暴露一处 RTCP lambda 捕获变量改名遗漏，修复后两项复建通过；原始失败日志保留在同目录。2026-10-31 验证时源码尚未提交；2026-12-19 已获得用户明确授权纳入源码交接。当前仍使用共享音频 FIFO，解码线程的 Qt 事件队列尚未限界，AVSync 等待帧仍由后续解码帧推进；没有完成多人实时混音或服务端每接收者 Pacer。

## P0 已完成并验证

| 项目 | 结果与证据 |
|---|---|
| 仓库与依赖审计 | 已记录客户端、服务端、媒体链路、依赖版本、固定容量与已知风险，见 `ARCHITECTURE.md` 和 `BUILD.md` |
| 环境配置 | 已增加 `dev`、`staging`、`prod` 三套客户端/服务端三行配置模板；构建脚本把所选配置复制到产物目录 |
| 密钥清理 | 服务端源码不再包含数据库用户名或密码；凭据来自进程环境，或权限严格为 `0600` 的 `server.env` |
| 仓库忽略规则 | 已覆盖构建目录、IDE 缓存、日志、抓包、录制、环境文件、证书和私钥；示例配置保留 |
| Windows 构建 | Qt 5.15.2 / MinGW 8.1 32 位，Debug 与 Release 均完成 qmake clean build |
| Windows 运行库封装 | 最终普通 Release 已补齐根运行库和 Qt 插件 DLL；新增 `Qt5Svg.dll`、`Qt5Test.dll` 两项传递依赖及递归依赖硬门禁；clean 打包会先清除脚本管理的旧 DLL/插件，避免陈旧 x64 文件污染 32 位产物；`WeMeetClient.exe --version` 可在隔离 PATH 独立启动并嵌入当前 Git Commit |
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

## 2026-10-06 RTC-T4/T5 标准媒体与客观质量

- RTC-T4 已补齐 `standard-media/v1`：Synthetic 音频为 48kHz/20ms 确定性 PCM，屏幕源带局部闪白并与周期 beep 共用发送端 `captureMs`；`test/fixtures/generate_media.py` 可离线生成短小参考素材和哈希清单，不提交大型媒体文件。测试构建为参考音频、接收 PCM、参考/接收视频样本及逐帧时间线统一记录 `frame_id + capture_ms + arrival_ms`；普通 Release 不包含该路径。
- `StatsCollector` 的音频证据进入 4096 帧有界内存队列，并按秒合并写入 PCM/TSV；PNG 编码仍在专用工作线程完成。最初同步逐帧写 PCM 会放大接收突发，现已用同机 dev 控制组证明批量写入后音频、摄像头和屏幕均无观测器制造的冻结。
- `test/analyzer/media_dump.py` 会校验 PCM/PNG 偏移、大小、格式、帧 ID、时间线和 SSRC，缺文件时返回 `missing/not_evaluated`。`assert_media_smoke.py` 已把三路 sender/receiver 证据完整性设为硬门禁并生成 `media-dump-summary.json`。
- RTC-T5 基础版已覆盖音频 RMS、Peak、削波、静音、FFT 对齐后的增益补偿 SNR、80ms 卡顿，以及视频 PSNR、SSIM、黑帧、重复帧、实际 FPS 和 500ms 冻结；统一输出 `objective-quality-v1.json`。基础依赖 `numpy/Pillow` 已检查；PESQ 依赖当前可用但分数仍明确为 `not_evaluated`，STOI/VMAF 为可选 `missing`，不会把依赖存在误写成指标通过，也不会导致基础报告解析失败。
- dev 验收 `test/artifacts/media-smoke/20261006-171443-01d0cc4e/report.md` 为 PASS：参考/接收音频均 2244 帧，SNR 22.626dB、削波和静音率为 0、80ms 卡顿为 0；摄像头/屏幕高层率 100%，偏色补偿 PSNR 35.86/48.30dB，最大接收间隔 67/104ms，500ms 冻结为 0；录制 23.88 秒且含 H.264 + AAC。服务 PID `38898`、`NRestarts=2` 前后稳定，一次性账号清理后剩余 0。
- Fast 报告 `test/artifacts/regression/20261006-171737-ff63f2e4/summary.md` 为 PASS：35 项分析/报告单测、5 项协议布局、C++ RTP/RTCP、生产 AEC、双账号 TCP 冒烟和 32 轮连接复用全部通过；一次性账号已清理。
- 相同候选连接 staging 的 `20261006-170206-6f2a395f`、`20261006-170752-64d4e2a8` 和 `20261006-171152-4434f14a` 捕获到 830～934ms 接收间隔、音频卡顿和一次高层率降至 41%；最后一轮接收音频比参考少 114 帧，服务 PID/重启数保持稳定。第二轮同时出现 SSH 快照超时，dev 同构控制组随后全部通过，因此这些结果作为公网路径波动证据保留，不能写成 staging/P1 通过，也不通过放宽门槛掩盖。

## 2026-10-06 RTC-T6～T9 自动化扩展

- RTC-T6 基础版已记录真实播放/呈现点：音频在 `AudioPlayback` 实际出队时保存 PCM，视频在远端 `QOpenGLWidget::paintGL()` 保存呈现证据；`FEATURE_RTC_AV_PRESENTATION_DELAY` 仅给远端视频增加有界两帧队列，本地预览不延迟，关闭开关可恢复旧路径。音频 FIFO underrun 会重新进入预缓冲，避免空缓冲后逐帧追赶。
- dev 报告 `test/artifacts/media-smoke/20261006-204733-c74f35d4/report.md` 为 PASS。闪白+beep 共匹配 13 个 cue，按“同发送端采集偏差与同接收端呈现偏差之差”计算，A/V offset P50=-69ms、P95=38ms、范围 -71～38ms，满足项目初始 -125～45ms 门槛。没有可靠跨机器墙钟或 RTCP-NTP 映射，因此 `cross_machine_e2e_delay` 明确为 `not_evaluated/null`。
- RTC-T7 已提供 baseline/mild/medium/severe/recovery 五档、ingress/egress/both、peer IP、UDP 8081 过滤和 dry-run；应用前等待双方入会后再稳定采样 5 秒，脚本在部分失败、正常结束和编排器 `finally` 都会清理。dev 双向 medium dry-run 保存在 `test/artifacts/netem-verify/dry-run.txt`；dev 实际应用因无免密 sudo 未改规则。
- staging 实际 mild 双向测试 `test/artifacts/media-smoke/20261006-213138-2eb743c5/report.md` 为 FAIL，但 netem 应用与清理均成功、服务 PID/重启数不变、规则和临时账号均清零。失败是有效体验证据：音频 SNR 17.63dB 但 80ms 卡顿占比 6.83%，摄像头约 17.79fps 且最大冻结 2.958s，屏幕最大间隔 981ms，A/V P95=48ms；不能把脚本正确清理写成媒体质量通过。
- staging recovery 双向测试 `test/artifacts/media-smoke/20261006-222602-a73a1dc8/report.md` 实际执行 5 秒 100% 丢包，再恢复到 100ms/30ms/5%/1.5Mbps；apply/cleanup 成功，`tc` 回到原 qdisc，服务 PID `927781`、`NRestarts=0`。媒体如实 FAIL：音频卡顿占比 18.15%，摄像头/屏幕约 13.44/7.85fps、最大间隔 5.122/1.935s，A/V P95=715ms。测试后的清理命令最初引用了错误工作目录，随后按 systemd 实际目录精确删除本轮用户 ID 73/74并核验剩余 0；该操作问题未影响 netem 清理或媒体证据。
- staging medium 双向 `test/artifacts/media-smoke/20261007-004114-b9d93820/report.md` 与 severe 双向 `20261007-004240-ffb89c8b/report.md` 均实际完成注入和幂等清理，服务 PID `1050330`、`NRestarts=0`，最终 qdisc 恢复 `mq/fq_codel`，数据库用户/会议/成员为 0/0/0。medium（100ms/30ms/5%/1.5Mbps）音频 stall 22.42%，摄像头/屏幕约 14.42/9.85fps、最大冻结 2.903/2.250s；severe（200ms/50ms/10%/800kbps）音频 stall 26.98%，摄像头/屏幕约 9.19/4.61fps、最大冻结 3.977/4.751s，均按硬门禁 FAIL。mild/medium/severe/recovery 四档都有真实失败证据，后续应调优而不是放宽阈值。
- RTC-T8a 传输客户端不创建窗口，使用真实 TCP 登录/进房/订阅/心跳/离房和 RTP-over-UDP/SFU 路由，报告仍把解码、渲染和客观画质标为缺失。第一版只按客户端总包数判定，且视频发布了 SFU 默认不会选择的低层 SSRC；重放旧 30 分钟 `20261006-223159-99e8035d` 后发现 4 路视频到 7 个订阅端共 28 条路径全缺，因此该报告不再是有效的视频转发或长稳 PASS。修正为高层 SSRC 和逐路径连续窗口后，staging `20261007-130719-c824816d` 与 vmxnet3 dev `20261007-131002-ccd5dc3b` 的 8 用户/2 视频 120 秒控制组均形成 12 个发布流、96 条发送/接收检查且 PASS；60 分钟结果以本节后续最新条目为准。
- 生命周期报告中，`20261006-220328-80c89de8` 完成 100/100 次正常进退房，`20261006-220453-51ef539c` 完成 50/50 次无协议离房的异常断连；dev 服务 PID `38898`、`NRestarts=2` 前后不变，残留成员与临时账号均为 0。5 分钟慢接收报告 `20261006-220730-1ab69066` 中正常 7 个接收端为 102,803～102,806 包，最小值是中位数的 99.998%，受控慢端仅消费 2,663 包，证明该负载下慢端未拖累其他下行。
- 传输重连 `20261006-221718-39fbbdbb` 为 PASS：受控客户端重连后继续发送/接收各 1,933 包。完全停止一个用户 UDP 读取的 `20261006-221818-057f0864` 也为 PASS：该用户收包为 0，其余 7 个客户端为 40,182～40,185 包，最小值是中位数的 99.998%；服务仍为 PID `38898`、`NRestarts=2`，临时账号清零。
- 传输级三路媒体启停 `20261006-230529-213faadd` 为 PASS：关闭期间音频/摄像头/屏幕均为 0 包，恢复后分别发送 2,000/349/150 包；该轮同时以真实服务验证 56 字节原生订阅布局，临时账号清零。负载仍不是可解码 H.264/Opus，不能替代 T8b。
- RTC-T9 的单机双客户端 30 分钟长稳 `test/artifacts/media-smoke/20261006-205835-a978f2c8/report.md` 为 PASS：持续 1,801.75 秒；音频/摄像头/屏幕连续窗 1801/1796/1791，网络丢包 P95=0、RTT P95=28.87ms、Jitter P95=18.31ms，最大卡顿 685.93ms，CPU 峰值 6.03%，最坏首尾 RSS 增长 232,968,192 字节，录制 59.92 秒 H.264+AAC，服务稳定。该结果不替代两个网络的 P1，也不替代 60 分钟原生 codec 多人长稳。
- RTC-T9 的双客户端正式 Opus/H.264/RTP 链路 60 分钟长稳 `test/artifacts/media-smoke/20261006-233118-f82b846d/report.html` 为 PASS：稳定采样 3,602.4 秒，音频/摄像头/屏幕连续窗 3601/3596/3591（接收 3600/3595/3590）；首 RTP 到呈现 P95 为 86/579/71ms，丢包 P95=0、RTT P95=27.86ms、Jitter P95=20.75ms，最大 stall 469.12ms，CPU 峰值 4.37%，最坏 RSS 增长 219,684,864 字节，10 项长稳门禁全部 PASS。59.99 秒录制为 1280×720 H.264 + 48kHz AAC；两次屏幕高层单秒丢包尖峰 11.11%/5.13% 已保留为 Bad Case。服务 PID `38898`、`NRestarts=2` 和二进制哈希前后不变，临时账号剩余 0。该结果仍是同机双进程，不替代 P1 或 8 人原生 codec。
- `test/run_server_restart_soak.ps1` 已真实验证 staging 的 systemd 进程/监听恢复。无间隔的 `20261006-224717-2578dd23` 在第 6 次触发 `StartLimitBurst=5/10s` 而 FAIL，服务随后恢复；按实际运维节奏间隔 3 秒的 `20261006-224919-33b5c1c4` 完成 20/20 次并 PASS，20 个 PID 均不同，TCP 连接与 RTP/UDP 探针全部成功，恢复 P50/P95/P99/最大值为 131/132/133/133ms。该测试只证明进程与监听恢复，在房客户端媒体跨重启保持 `NOT_EVALUATED`。
- 在房传输级重启 `test/artifacts/headless-restart/20261006-234902-c457aab9/recovery-report.html` 为 PASS：staging PID 从 `1036648` 变为 `1050330`，systemd 恢复 131ms；两名客户端重新登录、重新入会和订阅后继续发送 3216/2444 包、接收 2441/2439 包，90.14 秒总场景全部通过，一次性账号清理后剩余 0。该负载仍不是可解码 H.264/Opus，原生 codec、解码、渲染、画质和跨网络 E2E 保持缺失。
- 本轮最终 Fast `test/artifacts/regression/20261006-230842-ebb7226d/summary.md` 为 PASS：42 项分析/报告单测、6 项协议布局、C++ RTP/RTCP、生产 AEC、双账号 TCP 业务和 32 轮连接复用全部通过，临时账号清零。随后普通 Release 重新 qmake + clean build；递归检查 66 个 EXE/DLL 的 63 种导入后未解析依赖为 0，并在移除 Qt/MinGW SDK 的隔离 PATH 下完成版本与 5 秒 GUI 存活验证。
- DLL 门禁进一步发现 `audio/speex/bin` 的未使用 x64 `libogg.dll`/`libspeex.dll` 曾被通配复制进 32 位包；客户端实际只导入 32 位 `libspeexdsp.dll`。构建脚本现只复制后者并删除旧输出中的两个陈旧 DLL；staging TestAutomation clean build 递归检查 61 个 EXE/DLL，未解析导入为 0。最终普通 Release 仍会在全部测试后重建复核。

## 2026-10-07 最终无人值守验证与长稳结论

- 有效 8 用户/2 视频 staging 60 分钟传输长稳 `test/artifacts/headless/20261007-150800-rtc60clean` 已完整执行 3,600.399 秒，结果为 **FAIL**，不能继续沿用旧 30 分钟 PASS。12 个发布流的发送侧均满足 59 分钟连续门禁，但 84 条订阅接收路径全部未达到门槛；多个媒体路径在快照索引 1138、3410 同时出现真实零包窗，部分屏幕路径还有额外零包窗。总发送包 1,546,220，理论 7 路扇出 10,823,540，实际接收 9,267,132，聚合交付率 85.6202%。发送仍连续而接收发生断点，证明失败不是发布端停流；仅凭本次单机 runner 证据尚不能把根因唯一归到公网路径、SFU 下行或 runner 主机接收瓶颈。
- 上述长稳期间 staging 常驻服务始终为 PID `1050330`、`NRestarts=0`、SHA-256 `04e1f1dcd4d9d5e1c1ba80da6f278d1b3180ac3fca31153a2f12c290d90498c6`，测试后的精确账号、会议、成员清理为 0/0/0。`20261007-131250-7ab2583a`、`20261007-144609-fa3bc6b0` 和 `20261007-145000-rtc60sched` 分别因宿主中断、孤儿运行或并发污染而只算编排失败，不用于产品判定。
- 修复后的 dev 60 秒控制组 `test/artifacts/headless/20261007-161200-finaldev60` 为 PASS：6 个发布流、12 条逐路径检查全部通过，发送/接收均为 7,624 包；服务 PID `1340`、`NRestarts=0`、SHA-256 `d320e0a197fa274890cba62ed7903dc1a55cee73424e13ee2ba1d61eefb90b64` 前后不变，当前启动内核 `Tx Unit Hang` 为 0。该短控制组只排除了分析器必然失败，不能推翻 staging 60 分钟 FAIL。
- 最终 Fast `test/artifacts/regression/20261007-161347-a834294a/summary.md` 为 PASS：Fast 显式集合 56 项单测、6 项协议布局、C++ RTP/RTCP、生产 AEC、双账号 TCP 业务和 32 轮连接复用均通过。最终 Synthetic `test/artifacts/media-smoke/20261007-161432-1e9da583/report.md` 的 25 项媒体检查为 PASS：音频 SNR 22.732dB、削波/静音/80ms 卡顿均为 0；摄像头/屏幕高层率均为 100%，偏色补偿 PSNR 35.895/44.698dB，最大间隔 68/96ms、冻结 0；静音发送/接收恢复 0.578/0.985 秒，摄像头恢复 0.943 秒，23.88 秒录制含 H.264 + AAC。A/V 同步 13 个 cue 的 P50=-120ms、P95=33ms、范围 -125～33ms，虽通过 -125～45ms 门槛，但已触及负向下界，保留为调优风险。跨机器 E2E 仍为 `not_evaluated`。
- 最终普通 Release 从当前源码重新 qmake 并 clean build 通过。第一次门禁准确拦下输出目录遗留的 x64 `libgcc_s_seh-1.dll` 与 `libopencv_world420.dll`；打包脚本随后改为在 clean 时重建其管理的 DLL/Qt 插件集合。复跑后递归检查 62 个 EXE/DLL 均为 `pei-i386` 且未解析导入为 0，`--version` 为 `git=492594182be4_dirty`，在只保留 Windows 系统 PATH 时隐藏启动 5 秒未提前退出；TestAutomation Release 也重新 qmake + clean build，并通过 61 个 EXE/DLL 的同一门禁。两类包都包含 `Qt5Svg.dll`、`Qt5Test.dll`、32 位 `libspeexdsp.dll`，且不含 x64 `libogg.dll`/`libspeex.dll` 和两项陈旧文件；本轮缺 DLL/混架构问题已关闭。
- 最终静态/分析验证为 62/62 Python 单元测试、11 个 PowerShell 脚本解析、17 个场景 JSON、11 个 Headless 场景 dry-run 和 6 个 shell 脚本语法全部通过。netem 清理还用不存在的测试接口验证了失败返回码为 1、状态文件保留，随后精确移除临时文件且未改真实 qdisc。基础质量依赖 `numpy/Pillow` 可用，`scipy/pesq` 可导入但 PESQ 仍未评价；`pystoi` 缺失、VMAF 适配器未实现，对应指标继续为 `missing/not_evaluated`。

## 2026-10-18 RTC-T8/T9 长稳分段定位候选

- 针对 `20261007-150800-rtc60clean` 只能证明“发布持续、84 条订阅接收路径中断”却无法定位阶段的问题，本地权威服务端在既有 `FEATURE_RTC_TEST_TELEMETRY` 下新增约 1 秒的逐发布流 `recvfrom`、逐订阅端 `sendto`、发送错误和 UDP socket 缓冲窗口。快照生成已移到路由互斥锁外并继续走异步有界队列，避免随扇出增长延长媒体临界区；普通 Release 路径不变。
- Headless runner 新增根目录 `resources.jsonl`，按秒记录 CPU、RSS、线程、句柄/fd、每客户端 socket 缓冲、接收调用/超时/错误/无效包和接收循环最大调度间隔；Windows 主机 UDP 错误与 Linux `/proc/net/snmp` 计数明确标为 host scope，单 socket 内核丢包不可取时写入 `missing_fields`，不伪造为 0。
- `test/analyzer/server_forward.py` 将客户端 `publish_begin` 与服务端接收/逐订阅端转发窗口逐 SSRC 对齐；标准 8 用户 smoke/60m 场景要求该证据，缺少事件、`sendto` 错误或 `telemetry_queue_drop` 都判 FAIL。2026-10-18 本机已完成 Fast 中的 62 项 Python 分析/报告单测、两个目标场景 dry-run、直接运行被拒绝的负例、Python 语法编译、两份修改后 PowerShell 脚本解析和 `git diff --check`；均通过。
- 当前 dev VM 不能按旧地址访问：2026-10-18 本机核对显示 `192.168.0.103` 是当前 Windows 主机 `Bokun-Laptop` 自身，TCP 22 拒绝连接，且没有运行中的 `vmware-vmx` 进程。VM 很可能未启动或 DHCP 地址已变化；因此本轮服务端 qmake/clean build、部署和 120 秒真实 smoke **未执行**。staging 继续保持“关机不收费”，没有为本轮验证开机或产生计算资源费用。根因仍未确定。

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

## 2026-10-23 公网压测实测

- 当前 10 分钟双客户端 Synthetic 公网基线 `test/artifacts/media-smoke/20261023-223945-d5aaa34a` 为 **PASS**，稳定采样 602.57 秒。音频/摄像头/屏幕首 RTP 到首渲染分别为 59/28/57ms，网络丢包 P95=0、RTT P95=276.55ms、Jitter P95=18.56ms、最大卡顿 295.59ms、客户端 CPU 峰值 2.26%、最坏首尾 RSS 增长 221,831,168 字节；三路媒体连续 600/595/590 秒，59.99 秒录制含 H.264 + AAC，服务 PID `1426`、`NRestarts=0` 和普通 Release 哈希前后不变。首帧每类仅 1 个成功样本；报告中的 59/28/57ms 是本轮观测值，不能单独外推为 99% 首帧 SLA。
- 100 次有节奏建会/入会/离会 churn `test/artifacts/headless/20261023-staging-churn100` 为 **PASS**：100/100 次完成，观测成功率 100%，整周期 P50/P95/P99/最大值为 693.84/925.64/1541.95/1674.90ms。该样本满足当前“至少 100 次”的门禁，但仍是一次批次的点估计，不证明长期真实成功率必然大于 99%。
- 10 人全部发布音频、摄像头和屏幕的 180 秒场景 `test/artifacts/headless/20261023-staging-10u10v-smoke-r2` 为 **FAIL**。10/10 入会成功，发送 113,265 包、接收 278,293 包；30 条发送路径全部持续，但 270 条接收路径中音频 89/90、摄像头 8/90、屏幕 0/90 通过 170 秒连续门禁。runner CPU 峰值 2.91%、接收超时/错误均为 0；常驻普通 Release 没有服务端分段遥测，因此该轮不能把根因唯一归给 SFU。
- 10 人全部发布、单个接收端额外延迟 100ms 的 300 秒隔离场景 `test/artifacts/headless/20261023-staging-10u-slow-receiver` 为 **PASS**：9 个正常接收端最少/中位/最多收包 55,071/56,995/58,376，最少/中位比 96.62%，高于 90% 门槛；受损端仅收 2,710 包。该结果证明弱接收者没有明显拖慢其余 Headless 接收者，不等于全视频连续性通过。
- 当前 medium 双向 UDP netem `test/artifacts/media-smoke/20261023-225230-2f0881d3` 为 **FAIL**；实际施加 100ms 延迟、30ms 抖动、5% 丢包和 1.5Mbps 限速，结束后 qdisc/IFB 和数据库均清理。信令、三路 RTP、静音恢复、摄像头恢复、录制与相对 A/V 同步通过；音频出现 79 次 80ms 卡顿、卡顿占比 16.87%，摄像头约 12.85fps、最大冻结 3.076 秒，屏幕约 9.79fps、最大冻结 2.251 秒，清晰度和流畅度门禁失败。
- 10 人、10 路音频、2 名视频发布者的普通 Release 180 秒准入 `test/artifacts/headless/20261023-staging-10u2v-smoke` 为 **FAIL**：140 条逐路径检查中 139 条通过，唯一失败为 1 路屏幕接收在第 29 个窗口出现 1 个零包窗。随后临时部署本地权威源码 clean build 的 RtcTelemetry 候选复跑 `20261023-staging-10u2v-telemetry-smoke`，140 条中 138 条通过；同一屏幕 SSRC 在 SFU 接收和 9 路 `sendto` 上均连续，逐路各转发 869 包、`send_errors=0`，但两个客户端在同一秒为零包。服务端证据 PASS、runner CPU 峰值 3.33%、最大接收循环间隔 213.79ms、每客户端 UDP 接收缓冲 65,536 字节，故范围已收敛到 SFU `sendto` 之后，仍不能在共享公网路径、Windows 内核丢包和单进程 runner 消费之间唯一归因。验收后已恢复普通 Release，哈希为 `04e1f1dcd4d9d5e1c1ba80da6f278d1b3180ac3fca31153a2f12c290d90498c6`。
- 24 小时普通 Release Headless 长稳 `test/artifacts/headless/20261023-staging-10u2v-24h` 为 **FAIL**：计划 86,400 秒，实际运行 22,610.51 秒（6 小时 16 分 50.51 秒）后以 Windows socket `10054` 结束；结束时公网 SSH、TCP 8080 与 UDP 8081 均不可达，因此只能确认云主机或其公网网络失联，不能在没有腾讯云实例/账单事件证据时断言具体原因。10 个客户端均完成入会并在运行期收发过数据，累计发送 11,980,664 包、接收 96,165,531 包；14 条发送路径在 22,604 秒采样期内零包窗为 0，但 126 条接收路径合计有 2,518 个零包窗，除失联前最后 19～20 个连续零包窗外，部分视频路径更早已有间歇零包窗，所以这 6 小时不能写成连续性通过。资源证据共 22,605 个样本：runner CPU 峰值 5.56%、RSS 峰值 35,848,192 字节、线程峰值 25、fd 峰值 287、接收错误/无效包为 0，UDP `RcvbufErrors` 增量为 0；Windows 未提供内核 UDP drop 计数，按契约保持缺失。服务结束快照、数据库残留核定和 finally 清理均因 SSH 超时失败，测试用户 ID `203`～`212` 及关联会议/成员当前属于待核定、待精确清理状态。

## 当前部署现场

- `dev` VM：最后确认的工作目录为 `/home/hbk/Desktop/QtSave/WeMeetServer`，最后确认的普通 Release PID `1340`、`NRestarts=0`、版本 `git=492594182be4`，SHA-256 为 `d320e0a197fa274890cba62ed7903dc1a55cee73424e13ee2ba1d61eefb90b64`，替换前二进制为 `WeMeetServer.pre-492594182be4`。旧地址 `192.168.0.103` 在 2026-10-18 已由当前 Windows 主机占用且 22 端口拒绝连接，VM 当前地址、systemd 状态和监听状态未知；以上 PID/哈希只能作为最后已知现场，不能继续表述为当前在线。恢复联调时须先启动 VM 并重新读取 `ip addr`，再更新 dev 配置。
- dev 最终清理删除了 4 个已确认无会议/成员关联的历史 `codexrtc_` 自动化账号，当前该前缀账号为 0；本轮各测试的精确清理均为 0/0/0。2026-10-07 只读总量为 63 个用户、744 个会议、857 个成员，说明 dev 不是空库；其中历史业务/测试数据不属于本轮隔离账号，未擅自删除，后续应单独做数据一致性治理。
- `staging` 云主机：腾讯云上海二区实例 `ins-rzizxyp9`，4 核 8 GiB、Ubuntu 22.04.5、60 GiB 系统盘、30 Mbps 按流量计费；公网 `122.152.221.93` 已转为 EIP，2026-10-10 已在实例详情页复核资源类型与地址，私网 `172.17.0.9`。
- 2026-10-10 曾对 staging 执行正常关机并启用“关机不收费”；EIP `122.152.221.93` 保持绑定。2026-10-23 用户重新开机用于公网压测；2026-10-24 约 05:23（Asia/Shanghai）之后测试端不再收到媒体，约 05:23～05:24 连接被重置，06:08 复核公网 SSH、TCP 8080 与 UDP 8081 均超时。2026-10-26 再次从当前 Windows 主机复核，三个端口仍全部超时，同时 `cloud.tencent.com:443` 可达，排除了本机整体断网；实例电源、欠费和平台事件状态仍未从腾讯云控制台核定，因此当前只能记录“云主机或其公网网络失联”，不能把欠费写成既定根因。
- 云端源码工作目录 `/home/ubuntu/wemeet-src`；当前 systemd 常驻普通 Release 版本为最终提交 `git=492594182be4`，SHA-256 `04e1f1dcd4d9d5e1c1ba80da6f278d1b3180ac3fca31153a2f12c290d90498c6`；替换前版本保存在 `/home/ubuntu/wemeet-src/dist/server-release/WeMeetServer.pre-492594182be4`，可回滚。
- 2026-10-23 启动 24 小时任务前远端复核：普通 Release PID `19934`、`NRestarts=0`、systemd `active/running`；TCP 监听 `172.17.0.9:8080`，UDP 监听 `0.0.0.0:8081`，版本 `git=492594182be4`、SHA-256 `04e1f1dcd4d9d5e1c1ba80da6f278d1b3180ac3fca31153a2f12c290d90498c6`。medium netem 已恢复 `mq/fq_codel`，IFB 和状态文件均不存在；此前已结束测试的用户、会议、成员为 0/0/0。长稳结束时云主机不可达，`finally` 无法删除该轮 10 个隔离账号，也无法取得服务结束状态；恢复可达后必须按用户 ID `203`～`212` 精确核定并清理关联成员、会议和用户，再复核普通 Release、systemd 与监听端口。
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
- **P4 资源有界与订阅边界**：生产客户端当前只定义了 `Kernel::sendSubscribeRequest()`，未找到正式会议链对它的调用；服务端在没有订阅记录时默认允许转发，因此 Last-N 目前只冻结或恢复客户端视频解码，并不会让 SFU 停止对应视频转发。客户端已有一个最多 4096 包的全局视频发送 Pacer 队列，但服务端 `UDPServer` 仍由单接收线程在同一路由锁内直接 `sendto`，没有逐接收者 Pacer 或独立有界队列。既有慢接收端短测通过只能证明当次运行未拖垮其他接收者，不能写成结构上已经完成弱端隔离。
- **媒体一致性**：AVSync 已从解码、同步到渲染传入真实视频 SSRC，并按视频层独立归因；同一发布者的音视频相对同步直接使用共享 `captureMs`，但完整 RTCP/NTP 跨发布者绝对时间映射仍是部分接入。v2 编码器初值与两人会议策略已经统一为摄像头 500kbps/7Mbps、屏幕 1Mbps/6Mbps；运行期 `VideoEncoder::slot_setBitrate()` 直接修改已打开的 FFmpeg codec context，动态码率是否被当前 x264 封装即时采纳仍缺少编码输出码率证据。
- **服务端连接复用**：fd 半包状态清理、旧 I/O 任务未退出时拒绝复用以及 32 轮快速复用门禁已经实现并通过；更强的 connection generation/session 绑定仍应在 P3/P4 完成，以从类型层面阻止未来新增异步任务误操作复用后的 fd。
- **可观测性**：客户端诊断日志仍固定写到 `C:\temp`；服务端还没有 P2 所需的结构化日志、健康检查、发布回滚和备份恢复流程。
- **界面性能**：会议聊天仍由 `QTextBrowser` 累积 HTML，长会话需要改为有界列表模型。
- **公网空闲连接**：staging 在测试结束后仍观察到 9 条非测试 established TCP 8080 连接；当前服务端没有首包/登录握手超时、登录后空闲超时和每 IP/全局连接上限，需在 P3/P4 用 feature flag、指标和异常输入测试一起治理。
- **A/V 同步余量**：最终 Synthetic 虽通过现有 -125～45ms 门槛，但 P50=-120ms、最小值正好 -125ms，负向余量不足；在调整音频预缓冲、视频呈现队列或跨网络测试前不能据此宣称同步稳健。

这些问题已经登记，不在 P0 中扩大修改范围。详细阶段与验证条件见 `PLAN.md`。
