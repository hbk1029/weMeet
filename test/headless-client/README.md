# Headless transport client

`runner.py` 不创建 Qt 窗口，复用仓库内 `weemeet_proto.py` 登录、创建/加入、订阅、
心跳和离房协议，并使用真实 RTP 头通过 UDP 对 SFU 产生与接收确定性负载。它输出每客户端
`events.jsonl`、`qos.jsonl`，根目录 `resources.jsonl`，以及总 `summary.json`、`metrics.csv`、静态
`report.html`。资源证据包含进程 CPU/RSS/线程/句柄或 fd、每客户端 socket 缓冲区、接收循环调度
间隔和可获得的主机 UDP 错误；单 socket 内核丢包无法取得时会列入 `missing_fields`，不会写成 0。

账号只从 `WEMEET_HEADLESS_ACCOUNTS_JSON` 或两个既有 `WEMEET_TEST_*` 账号环境变量读取。
JSON 数组元素格式为 `{"account":"...","password":"..."}`；文件和报告都不保存凭据。
无人值守时优先使用 `test/run_headless_isolated.ps1`，它在进程内生成账号、保存服务前后快照，
并在 `finally` 中按本轮精确账号集合清理用户、会议和成员且要求三项归零。

```powershell
python test/headless-client/runner.py --scenario test/scenarios/headless_baseline_2_users.json --dry-run
python test/headless-client/runner.py --scenario test/scenarios/headless_baseline_2_users.json
python test/headless-client/runner.py --scenario test/scenarios/headless_churn_100.json
python test/headless-client/runner.py --scenario test/scenarios/headless_abnormal_exit_50.json
python test/headless-client/runner.py --scenario test/scenarios/headless_stop_udp_receiver.json
python test/headless-client/runner.py --scenario test/scenarios/headless_reconnect.json
python test/headless-client/runner.py --scenario test/scenarios/headless_media_toggle.json

# 需要服务端分段证据的 smoke/60m 必须使用隔离编排入口
.\test\run_headless_isolated.ps1 `
  -ScenarioPath .\test\scenarios\headless_room_8_users_2_video_smoke.json -Profile dev
```

普通无故障基线会额外输出 `transport-continuity.json`。SFU 在没有新鲜 RTCP RR 时默认选择
高层，所以 runner 的视频发布者发送已注册的摄像头/屏幕高层 SSRC；只发低层会产生发送计数，
却不会到达订阅者。分析器要求每个 `publish_begin` SSRC 在发送端及所有订阅端形成完整连续窗口：
60/30 分钟场景分别必须有连续 59/29 分钟非零证据，短场景保留 10 秒启动余量。零包或超过
2.5 秒的快照缺口会切断窗口；只有落在合格连续窗口之外的串行登录/订阅启动和最终部分窗可
占用余量。路径缺失或最长连续时长不足都失败。标准 8 用户/2 视频拓扑为 12 个发布流、96 条检查。

标准 smoke 与 60 分钟场景还设置 `require_server_forward_evidence=true`。服务端必须使用
`CONFIG+=rtc_test_telemetry` 构建；隔离脚本会采集本轮 journal 的 SFU 接收、逐订阅端转发、
`sendto` 错误和 socket 缓冲窗口，生成 `server/events.jsonl` 与 `server-forward-evidence.json`。
证据缺失、遥测队列溢出或任一发送错误都会失败。该对照用于区分 SFU 入站、SFU 下行和 runner
接收阶段，不提供跨机器墙钟对齐，也不能单独证明公网具体跳点的根因。

当前边界是 **T8a 传输并发/路由端**：信令和 RTP/UDP/SFU 路由为真实链路，但视频负载既不是
可解码 H.264 画面，也不是生产码率模型，因此不能把结果当成编解码、渲染、客观画质或带宽
容量通过。那些指标保持缺失，并继续由 TestAutomation 双客户端与后续原生 codec headless 负责。

生命周期场景复用同一组环境变量账号。`headless_churn_100` 每轮发送正常离房，
`headless_abnormal_exit_50` 则直接关闭 TCP/UDP，验证服务端断连清理。两者报告循环完成数及
P50/P95/P99，并且同样不声称验证媒体编解码质量。

慢消费和停止 UDP 接收场景会把受控客户端从正常接收者集合中剔除，再硬断言其余客户端的
最小收包数不低于正常接收中位数的 90%，用来证明单个慢接收者没有拖累其他下行。

`headless_media_toggle` 按场景分别停止并恢复音频、摄像头和屏幕 RTP。报告要求关闭窗口
最多只允许线程边界上的 1 个包，并要求每路恢复后重新出现发送包。

`headless_server_restart_recovery` 使用全端协调重连窗口；由
`test/run_in_room_restart_recovery.ps1` 在窗口内真实重启 staging systemd 服务，并要求新 PID、
双方重新登录/入会/订阅以及重启后双向 RTP 持续收发。`--run-id` 只接受字母、数字、点、
下划线和连字符，供编排器把服务与客户端证据固定到同一目录。这个场景仍然只证明传输恢复，
不会把确定性 RTP 负载写成原生 codec、解码、渲染、画质或 P1 跨网络验收通过。
