"""实时音视频统计仪表盘（终端 ASCII 渲染）

输入：StatsCollector 生成的 JSONL 文件
用法：
  python stats_viewer.py <stats.jsonl>          # 回放已完成的文件（汇总）
  python stats_viewer.py <stats.jsonl> --live   # 实时 tail 模式
  python stats_viewer.py <stats.jsonl> --html   # 生成 HTML 报告

依赖：无需额外 pip 包（仅标准库）
"""

import json
import os
import sys
import time
from collections import defaultdict


def parse_lines(filepath):
    """逐行解析 JSONL，返回记录列表。"""
    records = []
    with open(filepath, 'r', encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                records.append(json.loads(line))
            except json.JSONDecodeError:
                continue
    return records


def compute_summary(records):
    """汇总统计。"""
    if not records:
        return {}
    n = len(records)
    total_s = records[-1]["elapsed"]

    def avg(key_path, field):
        vals = []
        for r in records:
            v = r
            for k in key_path:
                v = v.get(k, {})
            if isinstance(v, dict):
                v = v.get(field, 0)
            vals.append(v)
        return sum(vals) / len(vals) if vals else 0

    def peak(key_path, field):
        best = 0
        for r in records:
            v = r
            for k in key_path:
                v = v.get(k, {})
            if isinstance(v, dict):
                v = v.get(field, 0)
            best = max(best, v)
        return best

    return {
        "duration_s": total_s,
        "samples": n,
        "audio": {
            "tx_kbps_avg": avg(["audio"], "tx_kbps"),
            "tx_kbps_peak": peak(["audio"], "tx_kbps"),
            "rx_kbps_avg": avg(["audio"], "rx_kbps"),
            "rx_kbps_peak": peak(["audio"], "rx_kbps"),
            "rx_pkts_avg": avg(["audio"], "rx_pkts"),
            "loss_hint": "rx_pkts < 50 表示丢包（期望 50pkt/s）",
        },
        "camera": {
            "tx_fps_avg": avg(["camera"], "tx_fps"),
            "tx_fps_peak": peak(["camera"], "tx_fps"),
            "tx_kbps_avg": avg(["camera"], "tx_kbps"),
            "rx_fps_avg": avg(["camera"], "rx_fps"),
            "rx_fps_peak": peak(["camera"], "rx_fps"),
        },
        "screen": {
            "tx_fps_avg": avg(["screen"], "tx_fps"),
            "tx_kbps_avg": avg(["screen"], "tx_kbps"),
            "rx_fps_avg": avg(["screen"], "rx_fps"),
        },
    }


def print_summary(summary):
    """打印汇总表格。"""
    if not summary:
        print("无数据")
        return

    print(f"\n{'='*60}")
    print(f"音视频质量统计汇总")
    print(f"{'='*60}")
    print(f"时长: {summary['duration_s']:.1f}s  |  采样点: {summary['samples']}")

    a = summary["audio"]
    print(f"\n── 音频 ──")
    print(f"  发送码率: 平均 {a['tx_kbps_avg']:.1f} kbps  峰值 {a['tx_kbps_peak']:.1f} kbps")
    print(f"  接收码率: 平均 {a['rx_kbps_avg']:.1f} kbps  峰值 {a['rx_kbps_peak']:.1f} kbps")
    print(f"  接收包数: 平均 {a['rx_pkts_avg']:.1f} pkt/s  (期望 ~50)")
    if a['rx_pkts_avg'] < 45:
        loss = (50 - a['rx_pkts_avg']) / 50 * 100
        print(f"  [WARN] 丢包率约: {loss:.1f}%")

    c = summary["camera"]
    print(f"\n── 摄像头视频 ──")
    print(f"  发送帧率: 平均 {c['tx_fps_avg']:.1f} fps  峰值 {c['tx_fps_peak']:.1f} fps")
    print(f"  发送码率: 平均 {c['tx_kbps_avg']:.1f} kbps")
    print(f"  接收帧率: 平均 {c['rx_fps_avg']:.1f} fps  峰值 {c['rx_fps_peak']:.1f} fps")
    if c['tx_fps_avg'] > 0 and c['rx_fps_avg'] > 0:
        fps_loss = (c['tx_fps_avg'] - c['rx_fps_avg']) / c['tx_fps_avg'] * 100
        print(f"  帧率保持: {100 - fps_loss:.1f}%  (丢帧率 {fps_loss:.1f}%)")

    s = summary["screen"]
    if s['tx_fps_avg'] > 0:
        print(f"\n── 屏幕共享 ──")
        print(f"  发送帧率: 平均 {s['tx_fps_avg']:.1f} fps")
        print(f"  发送码率: 平均 {s['tx_kbps_avg']:.1f} kbps")
        print(f"  接收帧率: 平均 {s['rx_fps_avg']:.1f} fps")

    print(f"\n{'='*60}")
    quality_score(a, c)


def quality_score(a, c):
    """简易质量评分（0-100）。"""
    score = 100
    issues = []

    # 音频丢包检查
    if a['rx_pkts_avg'] < 45:
        loss = (50 - a['rx_pkts_avg']) / 50 * 100
        score -= min(loss * 2, 30)
        issues.append(f"音频丢包 {loss:.1f}%")
    # 视频帧率检查
    if c['tx_fps_avg'] > 0 and c['rx_fps_avg'] > 0:
        fps_loss = (c['tx_fps_avg'] - c['rx_fps_avg']) / c['tx_fps_avg'] * 100
        if fps_loss > 5:
            score -= min(fps_loss * 2, 30)
            issues.append(f"视频丢帧 {fps_loss:.1f}%")
    # 视频帧率不足检查
    if c['tx_fps_avg'] < 20:
        score -= 10
        issues.append(f"发送帧率偏低 {c['tx_fps_avg']:.1f}fps")

    if score >= 90:
        grade = "优秀"
    elif score >= 75:
        grade = "良好"
    elif score >= 50:
        grade = "一般"
    else:
        grade = "差"

    print(f"质量评分: {score:.0f}/100  ({grade})")
    if issues:
        print(f"问题: {', '.join(issues)}")
    else:
        print("无显著质量问题")


def generate_html(records, summary, output_path):
    """生成 HTML 报告（简易 Chart.js 图表）。"""
    timestamps = [r["elapsed"] for r in records]
    a_tx = [r["audio"]["tx_kbps"] for r in records]
    a_rx = [r["audio"]["rx_kbps"] for r in records]
    c_tx_fps = [r["camera"]["tx_fps"] for r in records]
    c_rx_fps = [r["camera"]["rx_fps"] for r in records]

    html = f"""<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>音视频质量报告</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4"></script>
<style>
body {{ font-family: 'Microsoft YaHei', sans-serif; max-width: 1000px; margin: 20px auto; background: #f5f6fa; }}
.card {{ background: #fff; border-radius: 12px; padding: 20px; margin: 16px 0; box-shadow: 0 2px 8px rgba(0,0,0,0.1); }}
h2 {{ color: #333; margin: 0 0 16px 0; }}
.metrics {{ display: grid; grid-template-columns: repeat(4, 1fr); gap: 12px; }}
.metric {{ text-align: center; padding: 12px; background: #f0f7ff; border-radius: 8px; }}
.metric .value {{ font-size: 24px; font-weight: bold; color: #1677ff; }}
.metric .label {{ font-size: 12px; color: #888; margin-top: 4px; }}
</style></head><body>
<h1>WeMeetClient 音视频质量报告</h1>
<div class="card">
  <div class="metrics">
    <div class="metric"><div class="value">{summary['duration_s']:.0f}s</div><div class="label">测试时长</div></div>
    <div class="metric"><div class="value">{summary['audio']['rx_kbps_avg']:.1f}</div><div class="label">音频接收码率 (kbps)</div></div>
    <div class="metric"><div class="value">{summary['camera']['rx_fps_avg']:.1f}</div><div class="label">视频接收帧率 (fps)</div></div>
    <div class="metric"><div class="value">{summary['camera']['tx_fps_avg']:.1f}</div><div class="label">视频发送帧率 (fps)</div></div>
  </div>
</div>
<div class="card">
  <h2>音频码率</h2>
  <canvas id="audioChart" height="200"></canvas>
</div>
<div class="card">
  <h2>视频帧率</h2>
  <canvas id="videoChart" height="200"></canvas>
</div>
<script>
new Chart(document.getElementById('audioChart'), {{
  type: 'line',
  data: {{
    labels: {json.dumps(timestamps)},
    datasets: [
      {{ label: '发送码率 (kbps)', data: {json.dumps(a_tx)}, borderColor: '#1677ff', tension: 0.3 }},
      {{ label: '接收码率 (kbps)', data: {json.dumps(a_rx)}, borderColor: '#52c41a', tension: 0.3 }}
    ]
  }},
  options: {{ scales: {{ y: {{ beginAtZero: true, title: {{ display: true, text: 'kbps' }} }} }} }}
}});
new Chart(document.getElementById('videoChart'), {{
  type: 'line',
  data: {{
    labels: {json.dumps(timestamps)},
    datasets: [
      {{ label: '发送帧率', data: {json.dumps(c_tx_fps)}, borderColor: '#1677ff', tension: 0.3 }},
      {{ label: '接收帧率', data: {json.dumps(c_rx_fps)}, borderColor: '#fa8c16', tension: 0.3 }}
    ]
  }},
  options: {{ scales: {{ y: {{ beginAtZero: true, title: {{ display: true, text: 'fps' }} }} }} }}
}});
</script>
</body></html>"""

    out = output_path or os.path.splitext(sys.argv[1])[0] + "_report.html"
    with open(out, 'w', encoding='utf-8') as f:
        f.write(html)
    print(f"HTML 报告已保存: {out}")


def live_tail(filepath):
    """实时跟踪 JSONL 文件（tail -f 模式）。"""
    print(f"实时监控: {filepath}")
    print("按 Ctrl+C 退出\n")

    if not os.path.exists(filepath):
        print(f"等待文件创建: {filepath}")
        while not os.path.exists(filepath):
            time.sleep(0.5)

    with open(filepath, 'r', encoding='utf-8') as f:
        last_elapsed = 0
        while True:
            line = f.readline()
            if line:
                try:
                    r = json.loads(line.strip())
                    elapsed = r["elapsed"]
                    a = r["audio"]
                    c = r["camera"]
                    s = r["screen"]
                    # 单行摘要
                    print(f"\r[{elapsed:5.0f}s] "
                          f"音频 TX:{a['tx_kbps']:5.0f}kbps RX:{a['rx_kbps']:5.0f}kbps pkt:{a['rx_pkts']:3.0f}/s | "
                          f"摄像头 TX:{c['tx_fps']:4.0f}fps {c['tx_kbps']:5.0f}kbps RX:{c['rx_fps']:4.0f}fps | "
                          f"屏幕 TX:{s['tx_fps']:4.0f}fps RX:{s['rx_fps']:4.0f}fps  ",
                          end="", flush=True)
                    last_elapsed = elapsed
                except (json.JSONDecodeError, KeyError):
                    continue
            else:
                time.sleep(0.2)


def main():
    if len(sys.argv) < 2:
        print("用法: python stats_viewer.py <stats.jsonl> [--live|--html] [--output report.html]")
        print("  --live  实时跟踪模式")
        print("  --html  生成 HTML 图表报告")
        sys.exit(1)

    filepath = sys.argv[1]
    args = sys.argv[2:]

    if "--live" in args:
        live_tail(filepath)
        return

    records = parse_lines(filepath)
    if not records:
        print(f"文件为空或无法解析: {filepath}")
        sys.exit(1)

    summary = compute_summary(records)
    print_summary(summary)

    if "--html" in args:
        output = None
        if "--output" in args:
            idx = args.index("--output")
            if idx + 1 < len(args):
                output = args[idx + 1]
        generate_html(records, summary, output)


if __name__ == "__main__":
    main()
