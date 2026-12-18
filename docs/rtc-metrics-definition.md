# WeMeet RTC 指标定义

状态：RTC-T0 指标契约 v1；RTC-T2/T3/T9a 最小实现已验收

更新时间：2026-10-18

本文是 RTC 自动测试的指标、事件、聚合和准出语义的权威来源。RTC-T2/T3/T9a 对应的两客户端最小埋点、采集器和报告已经实现；RTC-T4～T9 的标准素材、完整质量、弱网、多人和长稳仍按 `rtc-test-plan.md` 推进，不能因最小闭环通过而写成已实现。

## 目标与边界

指标体系服务于两客户端基线、弱网、多人压力和长稳测试，覆盖可用性、流畅度、实时性、性能与稳定性。所有结果必须能定位到一次测试、一个进程会话、一个房间、一个用户和一条媒体流。

当前不以此文档重构 RTC 主链路，也不提前引入 ICE/TURN、媒体加密、硬编硬解、50 人选择性 SFU、AI/ASR 或外部数仓。本文中的阈值是 WeMeet 的初始工程门槛，不是飞书、ByteRTC 或其他产品的正式 SLA。

### 当前最小实现证据

- `FEATURE_RTC_QOS_TELEMETRY` 仅在 TestAutomation 变体启用；普通 Release 不含逐 SSRC 导出和测试控制器。
- 已观测字段包括 RTP 包/字节/码率、网络丢包、RTT、Jitter、重复/乱序、NACK/重传/IDR、编解码/渲染 FPS、音频 FIFO、队列/解码丢弃、首组帧/解码/渲染和卡顿。标准 PLI、完整 Jitter Buffer、SFU 下行队列、完整编码/解码耗时等未实现字段继续使用 `null + missing`。
- RTC-T9a 最新最终运行 `test/artifacts/media-smoke/20261006-144054-1fecba68` 持续 601.728 秒并生成 `summary.json`、`metrics.csv`、离线 `report.html`、Bad Case 和带 SHA-256 的 manifest；全部配置硬门槛为 PASS。这是两进程到公网 staging 的最小基线，不是 RTC-T9 30～60 分钟长稳或 P1 两网络验收。

## 通用语义

### 样本与时钟

- 一次用户行为从对应 `*_begin` 事件产生一个尝试样本；成功、失败或超时必须恰好结束该样本。
- 每次开麦、开摄像头、开屏幕、订阅和重新订阅都使用新的 `operation_id`，不能把多次启停合并成一个样本。
- 单进程耗时只使用 `monotonic_timestamp_us` 相减；`wall_timestamp_ms` 只用于跨进程对齐和报告展示。
- 跨机器端到端时延只有在时钟已同步，或已通过 RTCP SR 建立可验证映射时才命名为 `*_e2e_delay_ms`；否则必须命名为 `estimated_*`。
- 逐秒快照以相邻两次单调时钟的真实间隔 `delta_seconds` 归一化，不假定定时器恰好每 1 秒触发。

### 缺失、失败与超时

- 未实现、未采集、不适用和采集失败分别记录为 `missing`、`unavailable`、`not_applicable`、`collection_failed`；数值字段写 `null` 或省略，禁止写成 `0`。
- `0` 只表示采集成功且测量值确实为零，例如一个完整采样窗内没有 NACK。
- 延迟分位数只对成功样本计算，同时必须报告 `attempt_count`、`success_count`、`failure_count`、`timeout_count` 和 `latency_sample_count`，避免只展示幸存者。
- 超时样本计入成功率分母，结果为 `timeout`，但不混入成功延迟分位数；报告必须列出其归因字段。
- 采集器或异步队列丢弃统计时递增 `telemetry_dropped_records`，不能静默丢弃。

### 聚合与分位数

- 成功率：`success_count / attempt_count × 100%`。
- 卡顿时长占比：`累计卡顿时长 / 有效播放时长 × 100%`。
- P50/P90/P95/P99 使用 nearest-rank：对 `N` 个有效样本升序排列，取第 `ceil(P × N)` 个值。
- 报告同时保留样本数、最小值、最大值和最慢样本的完整归因字段。
- 默认保留异常值；只有明确记录规则、原因和剔除数量后才能清洗。启动预热期仅在场景配置显式声明时排除。

## 统一归因字段

每条事件和 QoS 快照使用同一组字段；不适用字段按缺失规则处理。

| 字段 | 语义 |
|---|---|
| `schema_version` | 记录格式版本，初始为 `rtc-test/v1` |
| `test_run_id` | 编排器生成的一次完整测试标识 |
| `session_id` | 一个客户端或服务端进程在本次测试中的会话标识 |
| `operation_id` | 一次登录、进房、发布、订阅、重连或离房尝试标识 |
| `room_id` | 服务端会议号；未知时为 `null` |
| `user_id` | 已登录用户 ID；登录成功前为 `null` |
| `ssrc` | 单条 RTP 流标识；业务事件不涉及媒体时为 `null` |
| `stream_type` | `audio`、`camera_low`、`camera_high`、`screen_low`、`screen_high` |
| `direction` | `send`、`receive` 或 `process` |
| `event_name` | 事件名称；QoS 快照固定为 `qos_snapshot` |
| `monotonic_timestamp_us` | 当前进程单调时钟微秒值 |
| `wall_timestamp_ms` | UTC Unix epoch 毫秒值 |
| `result` | `begin`、`success`、`failed`、`timeout` 或 `observed` |
| `error_code` | 稳定机器码；成功时为空 |
| `role` | `host`、`guest`、`headless` 或 `server` |
| `process_id` | 产生记录的进程 ID |
| `app_version` | 客户端或服务端应用版本 |
| `git_commit` | 产物内嵌 Git Commit |
| `protocol_version` | 自定义协议版本 |

第一版不修改业务协议传递 `test_run_id`。编排器按测试起止时间、会议号和服务端日志窗口补充服务端产物的运行上下文；因此同一 VM 同一时刻只允许一个 RTC 自动测试 run。若以后需要并发测试，再单独设计兼容的上下文传递协议。

## 事件定义

| 事件 | 触发点 | 结束或配对事件 | 初始超时 |
|---|---|---|---:|
| `process_started` | 进程完成参数解析和事件输出初始化 | `process_ended` | 不适用 |
| `login_begin` | 客户端开始一次登录请求 | `login_success` / `login_failed` | 10 s |
| `join_begin` | 用户发起创建或加入会议 | `join_success` / `join_failed` | 5 s |
| `publish_begin` | 一次媒体源从关闭切换为发布 | `first_rtp_sent` / `publish_failed` | 音频 1.5 s；视频 2 s |
| `subscribe_begin` | 客户端开始订阅一个远端用户或 SSRC | `first_rtp_received` / `subscribe_failed` | 5 s |
| `first_rtp_sent` | 对应 `operation_id + ssrc` 的首个 RTP 包成功交给 UDP Socket | 无 | 不适用 |
| `first_rtp_received` | 对应 SSRC 的首个合法、非探测 RTP 包到达客户端 | 无 | 不适用 |
| `first_frame_assembled` | 首个完整 Opus 帧或 H.264 access unit 组装完成 | 无 | 不适用 |
| `first_frame_decoded` | 解码器首次输出有效 PCM/YUV 帧 | 无 | 不适用 |
| `first_frame_rendered` | 音频首次进入实际播放回调，或视频首次完成 `paintGL()` | 无 | 不适用 |
| `stall_begin` | 媒体应播放且超过对应无帧阈值 | `stall_end` | 不适用 |
| `stall_end` | 新的可播放、解码或渲染帧恢复 | 无 | 不适用 |
| `reconnect_begin` | 已登录连接断开并开始重连 | `reconnect_success` / `reconnect_failed` | 10 s |
| `leave_begin` | 用户开始退出或主持人结束会议 | `leave_end` / `leave_failed` | 5 s |
| `telemetry_queue_drop` | 有界遥测队列发生丢弃 | 无 | 不适用 |
| `process_ended` | 正常完成、失败退出或被编排器终止 | 无 | 不适用 |

UDP 首包探测包、RTCP 包和 TCP 视频停止显示通知不计入 `first_rtp_*`。

## 可用性与首帧指标

| 指标 | 公式与样本 | 聚合 |
|---|---|---|
| `join_success_rate_5s` | 分母为全部 `join_begin`；5 秒内 `join_success` 为成功，其余失败或超时 | 成功率、失败/超时数 |
| `join_latency_ms` | `join_success - join_begin` | P50/P90/P95/P99/Max |
| `publish_first_rtp_success_rate` | 分母为全部 `publish_begin`；对应流在超时前出现 `first_rtp_sent` 为成功 | 按媒体类型和层聚合 |
| `publish_to_first_rtp_ms` | `first_rtp_sent - publish_begin` | P50/P90/P95/P99/Max |
| `subscribe_first_rtp_success_rate` | 分母为全部 `subscribe_begin`；超时前收到首 RTP 为成功 | 按接收流聚合 |
| `subscribe_to_first_rtp_ms` | `first_rtp_received - subscribe_begin` | P50/P90/P95/P99/Max |
| `subscribe_to_first_decode_ms` | `first_frame_decoded - subscribe_begin` | P50/P90/P95/P99/Max |
| `subscribe_to_first_render_ms` | `first_frame_rendered - subscribe_begin` | P50/P90/P95/P99/Max |
| `first_rtp_to_first_decode_ms` | `first_frame_decoded - first_rtp_received`；用于已激活媒体流水线，不替代订阅成功率 | P50/P90/P95/P99/Max |
| `first_rtp_to_first_render_ms` | `first_frame_rendered - first_rtp_received`；SSRC 在发布前预注册的场景用此项排除故意等待源开启的时间 | P50/P90/P95/P99/Max |
| `reconnect_success_rate_10s` | 分母为全部 `reconnect_begin`；10 秒内成功恢复为成功 | 成功率、错误码 |
| `leave_success_rate_5s` | 分母为全部 `leave_begin`；本地媒体和会议状态在 5 秒内完成清理为成功 | 成功率、未释放资源 |

## 每 SSRC QoS 快照

每个 `SSRC + direction` 每秒一条记录。计数器字段是当前采样窗增量，不是进程生命周期累计值。

| 字段 | 定义 | 单位 |
|---|---|---:|
| `send_bitrate_bps` | `8 × 发送字节增量 / delta_seconds` | bit/s |
| `recv_bitrate_bps` | `8 × 接收字节增量 / delta_seconds` | bit/s |
| `packets_sent` | 采样窗内成功交给 UDP Socket 的 RTP 包数 | packet |
| `packets_received` | 采样窗内通过 RTP 头校验的包数，重复包另计 | packet |
| `network_packet_loss_rate` | 乱序容忍后观察到的缺失序号数 / 预期包数 | ratio |
| `post_recovery_loss_rate` | 默认 1000 ms 恢复期限后仍缺失的包数 / 预期包数 | ratio |
| `rtt_ms` | RTCP RR 的 `A - LSR - DLSR`，从 1/65536 秒换算 | ms |
| `jitter_ms` | RFC 3550 interarrival jitter，按流 RTP 时钟频率换算 | ms |
| `duplicate_packets` | 重复 RTP 序号包数 | packet |
| `out_of_order_packets` | 乱序但最终接收的包数 | packet |
| `nack_sent` / `nack_received` | NACK 请求次数 | count |
| `nack_requested_packets` | NACK 请求覆盖的 RTP 包数 | packet |
| `retransmit_packets` | 发送端成功从缓存重发的 RTP 包数 | packet |
| `retransmit_miss_packets` | 请求包已不在重传缓存中的数量 | packet |
| `idr_request_sent` / `idr_request_received` | 当前自定义 IDR 请求次数 | count |
| `pli_sent` / `pli_received` | 标准 RTCP PLI 次数；当前未实现时必须为缺失 | count |
| `keyframe_count` | 编码或解码到的 IDR 关键帧数 | frame |
| `encode_fps` | 编码器产出帧数 / `delta_seconds`，按 Simulcast 层分别统计 | frame/s |
| `decode_fps` | 解码器输出帧数 / `delta_seconds` | frame/s |
| `render_fps` | 音频实际播放帧或视频 `paintGL()` 完成帧数 / `delta_seconds` | frame/s |
| `encode_time_ms` | 当前窗内单帧编码耗时均值，并保留窗内最大值 | ms |
| `decode_time_ms` | 当前窗内单帧解码耗时均值，并保留窗内最大值 | ms |
| `jitter_buffer_ms` | 音频当前可播放 FIFO 时长；完整 RTP Jitter Buffer 实现前标记 `audio_fifo_ms` | ms |
| `pacer_queue_ms` | Pacer 排队时长；当前未实现时为缺失 | ms |
| `downlink_queue_packets` | SFU 对该接收者的排队包数；无队列实现时为缺失 | packet |
| `downlink_queue_bytes` | SFU 对该接收者的排队字节数；无队列实现时为缺失 | byte |
| `dropped_by_queue` | 有界发送队列主动丢弃包数 | packet |
| `dropped_by_audio_fifo` | 音频 FIFO 满后丢弃的帧数 | frame |
| `dropped_by_jitter_buffer` | Jitter Buffer 判定过期或无效的包数 | packet |
| `dropped_by_decoder` | 解码错误或追帧策略丢弃的帧数 | frame |
| `dropped_by_renderer` | 已解码但未实际渲染的帧数 | frame |

网络原始丢包、恢复后丢包、SFU 队列丢弃、Jitter Buffer 丢弃、解码器丢帧和渲染丢帧必须分别统计，不能用单一 `loss` 字段替代。

### Headless 逐 SSRC 传输连续性

无故障基线额外输出 `transport-continuity.json`。发布集合来自每个 `publish_begin` 的 `user_id + ssrc + stream_type`，不能从预期配置凭空补齐；每个发布流必须同时具有本发布端的 `send` 快照和其余所有订阅端的 `receive` 快照。每条检查至少记录 `rows`、`active_coverage_seconds`、`zero_windows`、`packets_total` 和 `pass`。

- 8 用户、8 路音频、2 路摄像头和 2 路屏幕应得到 12 个唯一发布流、96 条检查，即每流 1 个发送端加 7 个接收端。
- 60 分钟场景的每条路径必须存在连续至少 3540 秒的非零窗口，30 分钟至少连续 1770 秒；短场景保留串行登录、入会和订阅的 10 秒启动余量。
- 零包或相邻快照间隔超过 2.5 秒会切断连续窗口；串行启动和停止后的最后部分窗只有位于合格连续窗口之外时才可占用明确余量。最长连续窗口不足、发布流数量不足或接收路径缺失均为 FAIL。
- 弱网、重连、主动停收、媒体启停和 churn 场景具有预期中断，不使用无中断连续性门禁，必须按各自场景契约评价。
- 该门禁只证明 RTP/UDP/SFU 传输；`decode_fps`、`render_fps` 和客观媒体质量在 Headless 随机载荷下继续保持缺失。

### Headless 分段定位与资源证据

要求服务端转发证据的场景额外输出 `server/events.jsonl` 和 `server-forward-evidence.json`。服务端在 `FEATURE_RTC_TEST_TELEMETRY` 下按约 1 秒窗口记录 `server_receive_snapshot`、逐订阅端 `server_forward_snapshot` 与 `server_udp_socket_snapshot`；字段至少包括发布用户、订阅用户、SSRC、媒体类型、窗口时长、收包/字节、转发包/字节、`sendto` 错误数及实际 `SO_RCVBUF/SO_SNDBUF`。快照在路由锁外进入异步有界队列，不允许媒体线程逐包写盘。

- 发布端连续而 `server_receive_snapshot` 中断，只能定位到发布端至 SFU `recvfrom` 之前；不能仅据此区分公网、主机网络栈或服务端调度。
- 服务端接收连续而某个 `server_forward_snapshot` 中断，定位到 SFU 订阅/选层/下行发送阶段；`send_errors` 非零是独立失败。
- 服务端逐订阅端转发连续而客户端接收中断，定位到 SFU `sendto` 之后至 runner 消费之前；需要结合接收 socket、主机 UDP 错误和 runner 调度证据继续判断。
- `telemetry_queue_drop` 会使本轮服务端证据直接 FAIL；丢失的观察样本不能解释为业务零包或成功。

Headless 根目录的 `resources.jsonl` 使用 `rtc-resource/v1`，每秒记录进程 CPU、RSS、线程、句柄/文件描述符、每客户端 UDP socket 缓冲区、接收调用/超时/错误/无效包增量和接收循环最大调度间隔。Windows 只能从 `GetUdpStatisticsEx` 取得主机级 UDP 接收错误，无法从标准 API 得到单 socket 内核丢包；Linux 从 `/proc/net/snmp` 记录主机级 `InErrors/RcvbufErrors`。两类主机计数必须标记 `scope=host`，不可冒充当前进程或当前 socket；采集不到的值放入 `missing_fields`，不能写成 `0`。

## 卡顿定义

有效播放区间从对应流首次可播放/可渲染开始，到用户主动关闭、取消订阅、离房或进程结束为止。主动静音、主动关摄像头、Last-N 有意冻结和场景声明的停播区间不计为异常卡顿。

- 音频卡顿：媒体应播放时，连续 80 ms 没有新的可播放 PCM 帧；`stall_begin` 发生在阈值到达时，恢复帧产生 `stall_end`。
- 视频解码卡顿：连续 500 ms 没有新的解码帧。
- 视频渲染卡顿：连续 500 ms 没有新的已渲染帧。
- 卡顿持续时间从 `stall_begin` 到 `stall_end`，不包含触发阈值前的容忍窗口。
- 同时保留 `audio_stall_80/120/200`、`video_decode_stall_200/500`、`video_render_stall_200/500`、累计时长和 `max_continuous_stall_ms`。
- 测试结束时仍未恢复的卡顿在有效播放区间结束点闭合，并标记 `ended_by_session=true`。

## 进程与服务端资源快照

| 字段 | 定义 |
|---|---|
| `cpu_percent` | 进程 CPU 时间增量 / 墙钟增量 / 逻辑 CPU 数 × 100 |
| `rss_bytes` | 当前驻留集大小 |
| `thread_count` | 当前进程线程数 |
| `open_file_descriptors` | Linux FD 数；Windows 对应 Handle 数，并注明平台 |
| `udp_rx_errors` | 主机 UDP receive errors 的采样窗增量 |
| `udp_kernel_drops` | Socket 或内核可提供的 UDP drop 计数增量 |
| `room_count` | 服务端当前会议数 |
| `user_count` | 服务端当前在线或在房用户数，必须标明口径 |
| `published_stream_count` | 服务端当前注册并活跃的媒体 SSRC 数 |
| `telemetry_queue_depth` | 遥测有界队列当前深度 |
| `telemetry_dropped_records` | 遥测队列累计丢弃记录数 |

Linux 主机级 UDP 计数不能伪装成单个 WeMeet 进程的精确计数，报告需标记 `scope=host`。

## 客观质量指标

质量分析只在标准输入和接收端输出已经完成时间、帧率、分辨率与像素格式对齐后运行。

- 音频第一版：RMS、Peak、削波比例、静音率、SNR、卡顿次数和时长。
- 视频第一版：PSNR、SSIM、黑帧、重复帧、实际帧率、冻结次数、冻结时长和最大连续冻结。
- VMAF、STOI、PESQ 为可选指标；依赖缺失时报告 `missing`，不能使基础报告解析失败。
- POLQA 不属于当前依赖范围。
- AEC 完整阶段记录 ERLE、残余回声能量、收敛时间、双讲近端保留程度、CPU 和播放参考时延；试听结果作为独立人工证据。P0 已先落地下面的确定性软件门禁，但未采集的残余回声、收敛时间和 CPU 仍为缺失，不能写成 `0`。

### P0 确定性视频质量门禁

在完整 RTC-T4/T5 之前，Synthetic 双客户端基线先使用以下最小客观门禁替代逐轮人工目测；它只适用于当前确定性图像，不扩张为外部 SLA：

- 每路至少配对 5 个发送参考/接收解码样本；高层目标分辨率采样率 `>= 95%`（摄像头 640×480、屏幕 1280×720）。
- 固定通道色偏补偿后的 PSNR 均值 `>= 30 dB`，SSIM 均值 `>= 0.90`，参考边缘上的梯度保真均值 `>= 0.65`，重复样本率 `<= 10%`。原始 PSNR仍保留，但当前 RGB↔YUV 非对称色阶产生的 DC 偏移不直接作为模糊判据。
- 有效接收帧率 `>= 20 FPS`，帧间隔 P95 `<= 120 ms`，连续无解码帧超过 500ms 的冻结次数必须为 0。场景声明的主动停播按发送参考时间线分段，不计为卡顿。
- 低分辨率、同分辨率模糊和人工插入接收冻结必须分别存在自动负例，防止只验证正常样本。

### P0 确定性软件 AEC 门禁

Fast 使用生产 `AudioDsp` 与同一 SpeexDSP DLL，输入 48kHz/20ms 确定性播放参考、两帧声卡延迟和短房间响应；收敛后再注入独立近端信号形成双讲。该门禁只用于发现算法、参考队列和固定处理延迟回归，不扩张为真实设备或房间 SLA：

- 收敛后回声返回损耗增强 ERLE `>= 10 dB`。
- 在 0～40ms 对齐窗口内，双讲输出与近端参考的相关度 `>= 0.75`，估计近端增益处于 `[0.20, 5.0]`。
- 报告实际最佳对齐延迟；超出 40ms 时不得通过。
- 真实扬声器/麦克风耦合、系统声卡缓冲、耳机条件和主观人声可懂度保留一次最终人工确认；软件门禁不得覆写既有人工失败记录。

### P0 音频静音与恢复门禁

非重连基线在持续音频已经建立后执行 4 秒主动静音并恢复。主动静音是场景声明的无媒体区间，不计入音频卡顿；它单独按以下规则判定：

- 静音事件后留 1 秒传播余量，发送端 `audio.tx_pkts` 和接收端 `audio.rx_pkts` 在恢复事件前都必须至少有 2 个采样窗口且全部为 `0`。
- 从第二个 `audio_on` 事件起，发送端和接收端首个非零音频包窗口都必须在 5 秒内出现。
- 无真实采集设备的 Hardware 场景可标为 `SKIP`；Synthetic 场景样本不足、静音期间仍有包或恢复超时必须为 `FAIL`，不能写成 `0` 或 PASS。

## 延迟与音画同步

- 精确音频时延：`audio_playout_timestamp - audio_capture_timestamp`。
- 精确视频时延：`video_render_timestamp - video_capture_timestamp`。
- 未完成跨机器时钟映射时：`estimated_e2e_delay_ms = RTT/2 + jitter_buffer_delay + decode_time + render_queue_delay`。
- `av_sync_offset_ms = video_e2e_delay_ms - audio_e2e_delay_ms`；正值表示视频比音频更晚。
- 当前基础版不直接相减发送端与接收端时钟，而按每个同周期 cue 计算：`capture_skew_ms = video_capture_ms - audio_capture_ms`、`presentation_skew_ms = video_present_ms - audio_playout_ms`、`av_sync_offset_ms = presentation_skew_ms - capture_skew_ms`。前一组时间戳共享发送端会话时钟，后一组共享接收端 `StatsCollector` 时钟，因此两个时钟原点在差分中抵消；该值只代表相对 A/V 同步，不能命名或解释为跨机器绝对 E2E。
- 闪白画面和同步 beep 场景输出 P50/P95/Max。初始实验门槛为 `-125 ms <= av_sync_offset_ms <= +45 ms`。
- 分母为同时检测到音频 beep 与画面 checker 的匹配 cue，基础场景至少 5 个；输出匹配数、P50/P95/Min/Max。样本不足为 `NOT_EVALUATED`，任一样本越过上下界则为 `FAIL`。`cross_machine_e2e_delay` 在缺少同步墙钟或可验证 RTCP-NTP 映射时必须为 `not_evaluated/null`。

## 初始准出线

### 基线网络

| 门槛 | 初始值 |
|---|---:|
| 5 秒进房成功率 | `>= 99%`，样本数 `>= 100` |
| 音频首包发送成功率 | `>= 99%` |
| 视频首帧渲染成功率 | `>= 99%` |
| 音频发布到首包 P95 | `<= 1500 ms` |
| 视频订阅到首帧渲染 P95 | `<= 2000 ms` |
| 音频 80 ms 卡顿时长占比 | `< 0.5%` |
| 视频 500 ms 渲染冻结时长占比 | `< 1%` |
| 网络传输延迟 P95 | `< 400 ms`；精确或估算必须在字段名中区分 |
| 客户端 Crash | `0` |
| 服务端异常退出 | `0` |
| SFU UDP 内核丢包 | `0`；采集范围必须可用 |
| 无界队列 | `0` 个；未实现有界策略时该门槛失败而非缺失 |

### 中度弱网

条件：单向延迟 100 ms、抖动 30 ms、随机丢包 5%、带宽 1.5 Mbps。

准出要求：客户端和 SFU 不崩溃；NACK/重传产生证据；码率或 Simulcast 层能够下降；队列不持续增长；网络恢复后码率逐步恢复；弱网用户不影响正常用户；所有失败均有事件、指标和日志归因。音频可理解性在自动客观指标之外保留人工确认。

### 资源与稳定性

- 8 人在房、2 路摄像头连续 60 分钟。
- 8 人在房、4 路摄像头连续 30～60 分钟。
- 反复进退房 100 次；客户端异常退出 50 次；服务端重启恢复 20 次。
- 结束后房间、用户、SSRC、线程、Socket/Handle 回到稳定基线，RSS 和队列没有持续线性增长，一个慢接收者只影响自身下行。

这些门槛只有在所需指标已采集、样本数满足且对应场景实际执行后才能判定 PASS；否则结果为 `NOT_EVALUATED`，不能判定为通过。

2026-10-31 首包埋点实现：`first_rtp_sent` 由 `RtpClient::packetSent` 在 `UdpClient::sendData` 实际写成功后触发；Pacer 入队和空载荷 NAT probe 均不算发送成功。重构前后的首包时延报告需注意此修正，不沿用旧排队时刻作为实际发送证据。
