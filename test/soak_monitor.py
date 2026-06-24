"""长稳浸泡监控：采集服务端(SSH) + 客户端(本地进程)指标，输出 CSV。

用法：
  python soak_monitor.py --server 192.168.91.74 --duration 120 --output soak.csv

每 10 秒一行：时间戳, 服务端RSS(MB), CPU%, 线程数, fd数, TCP连接数,
                    客户端A_RSS(MB), A_CPU%, A_线程数,
                    客户端B_RSS(MB), B_CPU%, B_线程数
"""

import subprocess
import time
import sys
import os
import csv
import argparse
from datetime import datetime, timedelta

def collect_server(server_ip):
    """SSH 采集服务端指标。返回 dict。"""
    cmd = (
        f"ssh -o StrictHostKeyChecking=no -o ConnectTimeout=5 hbk@{server_ip} "
        f"/tmp/srv_stats.sh"
    )
    try:
        out = subprocess.check_output(cmd, shell=True, timeout=8, stderr=subprocess.DEVNULL)
        text = out.decode('utf-8', errors='replace').strip()
        result = {}
        for part in text.split():
            if ':' in part:
                k, v = part.split(':', 1)
                try:
                    result[k] = float(v.strip())
                except ValueError:
                    result[k] = 0
        return result
    except Exception:
        return {}

def collect_client_process(name="WeMeetClient"):
    """PowerShell 采集本地客户端进程指标。返回 (rss_mb_avg, cpu_avg, threads_avg, count)。"""
    script = (
        f"Get-Process {name} -ErrorAction SilentlyContinue | "
        "ForEach-Object { '{0} {1} {2}' -f $_.WorkingSet64, $_.CPU, $_.Threads.Count }"
    )
    try:
        out = subprocess.check_output(
            ['powershell', '-Command', script],
            timeout=10, stderr=subprocess.DEVNULL
        )
        lines = out.decode('utf-8', errors='replace').strip().split('\n')
        if not lines or lines[0] == '':
            return 0, 0, 0, 0
        rss_list, cpu_list, thr_list = [], [], []
        for line in lines:
            parts = line.split()
            if len(parts) >= 3:
                rss_list.append(float(parts[0]) / 1024 / 1024)
                cpu_list.append(float(parts[1]))
                thr_list.append(int(parts[2]))
        n = len(rss_list)
        if n == 0:
            return 0, 0, 0, 0
        return sum(rss_list)/n, sum(cpu_list)/n, sum(thr_list), n
    except Exception:
        return 0, 0, 0, 0

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--server', default='192.168.91.74')
    parser.add_argument('--duration', type=int, default=120, help='浸泡时长(分钟)')
    parser.add_argument('--interval', type=int, default=10, help='采集间隔(秒)')
    parser.add_argument('--output', default='soak_result.csv')
    args = parser.parse_args()

    print(f"浸泡监控启动: {args.duration}分钟, 每{args.interval}秒采集")
    print(f"服务端: {args.server}, 输出: {args.output}")
    print(f"开始时间: {datetime.now().strftime('%H:%M:%S')}")
    print("按 Ctrl+C 停止\n")

    header = ["timestamp", "elapsed_min",
              "srv_rss_mb", "srv_cpu", "srv_threads", "srv_fd", "srv_tcp",
              "cli_count", "cli_rss_mb", "cli_cpu", "cli_threads"]

    end_time = datetime.now() + timedelta(minutes=args.duration)
    start_time = time.time()

    with open(args.output, 'w', newline='', encoding='utf-8') as f:
        writer = csv.writer(f)
        writer.writerow(header)

        iteration = 0
        while datetime.now() < end_time:
            elapsed = time.time() - start_time
            ts = datetime.now().strftime('%H:%M:%S')
            elapsed_min = elapsed / 60.0

            srv = collect_server(args.server)
            cli_rss, cli_cpu, cli_thr, cli_n = collect_client_process()

            row = [ts, f"{elapsed_min:.1f}",
                   srv.get('RSS', 0) / 1024, srv.get('CPU', 0), int(srv.get('THR', 0)),
                   int(srv.get('FD', 0)), int(srv.get('TCP', 0)),
                   cli_n, f"{cli_rss:.1f}", f"{cli_cpu:.1f}", cli_thr]
            writer.writerow(row)
            f.flush()

            iteration += 1
            print(f"\r[{ts}] 已运行 {elapsed_min:5.1f}min | "
                  f"服务端 RSS:{srv.get('RSS',0)/1024:5.1f}MB CPU:{srv.get('CPU',0):4.1f}% "
                  f"线程:{int(srv.get('THR',0)):3d} fd:{int(srv.get('FD',0)):4d} "
                  f"| 客户端 x{cli_n} RSS:{cli_rss:.0f}MB",
                  end="", flush=True)

            time.sleep(args.interval)

    print(f"\n\n监控完成: {args.output}")
    print(f"总时长: {(time.time() - start_time)/60:.1f} 分钟")


if __name__ == '__main__':
    main()
