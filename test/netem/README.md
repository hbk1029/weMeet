# WeMeet UDP netem

这些脚本只对 RTP/RTCP 的 UDP 端口应用 `tc/netem`，TCP 信令不进入损伤队列。
`apply.sh` 在覆盖未知根 qdisc 前会拒绝执行，并在 `/run/wemeet-netem/` 保存恢复状态；
`cleanup.sh` 可重复执行，且状态文件不存在时严格 no-op，避免 apply 在接管前失败却误删正常
root qdisc。清理后会重新读取 qdisc/IFB 状态；恢复不完整时返回失败并保留状态文件，供后续
重试，测试报告不得把这种情况写成通过。正常使用先执行 `--dry-run`：

```bash
bash apply.sh --profile medium --direction both --udp-port 8081 --dry-run
sudo bash apply.sh --profile medium --direction both --udp-port 8081
sudo bash cleanup.sh
```

`--peer-ip` 可把规则限制到单个客户端公网 IP。`recovery` 先制造 5 秒 UDP
全丢，再自动恢复到 medium 档。异常、超时和人工中断时，调用方仍必须在
`finally`/trap 中执行 `cleanup.sh`。

Ingress/both 模式只使用本轮创建的 `ifb-wemeet`；若同名 IFB 已存在，`apply.sh` 拒绝
接管，避免覆盖或删除其他网络测试的设备。
