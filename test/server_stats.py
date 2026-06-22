"""Collect server-side metrics via SSH -- non-invasive, OS-level only.

Usage:
  python server_stats.py              # one-shot snapshot (JSON)
  python server_stats.py --watch 10   # every 10 seconds (CSV lines)
  python server_stats.py --watch 10 --duration 3600  # 1 hour
"""

import subprocess
import json
import sys
import time
import os
import socket

VM_IP = "192.168.91.209"
VM_USER = "hbk"
SRV_BIN = "WeMeetServer"
SSH_BASE = [
    "ssh", "-o", "StrictHostKeyChecking=no",
    "-o", "ConnectTimeout=5",
    f"{VM_USER}@{VM_IP}",
]
MYSQL_CMD = 'mysql -u root -p"Hbk_20041029" -e'


def ssh(cmd, timeout=15):
    """Run command on VM, return stdout string."""
    env = {**os.environ}
    r = subprocess.run(
        SSH_BASE + [cmd],
        capture_output=True, text=True, timeout=timeout, env=env,
    )
    return r.stdout.strip()


def collect_snapshot():
    """Collect a single snapshot of server metrics."""
    stats = {}
    ts = time.time()
    stats["timestamp"] = ts
    stats["iso"] = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(ts))

    # 1. Server process
    out = ssh(f"pgrep -a {SRV_BIN}")
    stats["server_pid"] = out if out else "NOT_RUNNING"
    if not out:
        return stats

    pid = out.split()[0]

    # 2. Memory / CPU
    out = ssh(f"ps -p {pid} -o rss=,vsz=,pcpu= --no-headers 2>/dev/null")
    if out:
        parts = out.split()
        stats["rss_kb"] = int(parts[0]) if len(parts) > 0 else 0
        stats["vsz_kb"] = int(parts[1]) if len(parts) > 1 else 0
        stats["cpu_pct"] = float(parts[2]) if len(parts) > 2 else 0.0

    # 3. Thread count
    out = ssh(f"ps -p {pid} -o nlwp= --no-headers 2>/dev/null")
    stats["threads"] = int(out.strip()) if out.strip() else 0

    # 4. File descriptors
    out = ssh(f"ls -1 /proc/{pid}/fd 2>/dev/null | wc -l")
    stats["fd_count"] = int(out.strip()) if out.strip() else 0

    # 5. TCP connections on 8080
    out = ssh("ss -tn state established '( sport = :8080 )' 2>/dev/null | tail -n +2 | wc -l")
    stats["tcp_connections"] = int(out.strip()) if out.strip() else 0

    # 6. TCP listen queue
    out = ssh("ss -tln sport = :8080 2>/dev/null")
    stats["tcp_listen"] = out if out else "N/A"

    # 7. UDP receive queue
    out = ssh("ss -uln sport = :8081 2>/dev/null")
    stats["udp_listen"] = out if out else "N/A"

    # 8. Network error counters
    out = ssh("netstat -su 2>/dev/null | grep -E 'packet receive errors|receive buffer errors|send buffer errors' || true")
    stats["udp_errors"] = out.replace("\n", " | ") if out else "N/A"

    # 9. System load
    out = ssh("cat /proc/loadavg 2>/dev/null")
    stats["loadavg"] = out if out else "N/A"

    # 10. MySQL status (connection count, questions)
    out = ssh(
        f'{MYSQL_CMD} "SHOW STATUS LIKE \'Threads_connected\'" wechat_db 2>/dev/null'
    )
    try:
        stats["mysql_threads_connected"] = int(out.split("\n")[1].split("\t")[1]) if "\t" in out else -1
    except Exception:
        stats["mysql_threads_connected"] = -1

    out = ssh(
        f'{MYSQL_CMD} "SHOW STATUS LIKE \'Questions\'" wechat_db 2>/dev/null'
    )
    try:
        stats["mysql_questions"] = int(out.split("\n")[1].split("\t")[1]) if "\t" in out else -1
    except Exception:
        stats["mysql_questions"] = -1

    return stats


def csv_header():
    return ("ts,iso,pid,rss_kb,vsz_kb,cpu_pct,threads,fd_count,"
            "tcp_conn,mysql_conns,mysql_qps,load1m,load5m")


def csv_line(snap, prev_snap=None):
    """Convert snapshot to CSV line."""
    load = snap.get("loadavg", "0 0 0").split()
    qps = 0
    if prev_snap:
        dt = snap["timestamp"] - prev_snap["timestamp"]
        if dt > 0:
            qps = (snap.get("mysql_questions", 0) - prev_snap.get("mysql_questions", 0)) / dt
    return (f"{snap['timestamp']:.0f},{snap['iso']},"
            f"{snap.get('server_pid','?')},"
            f"{snap.get('rss_kb',0)},{snap.get('vsz_kb',0)},"
            f"{snap.get('cpu_pct',0):.1f},{snap.get('threads',0)},"
            f"{snap.get('fd_count',0)},{snap.get('tcp_connections',0)},"
            f"{snap.get('mysql_threads_connected',-1)},"
            f"{qps:.1f},"
            f"{load[0] if len(load)>0 else '0'},"
            f"{load[1] if len(load)>1 else '0'}")


def main():
    watch_interval = None
    duration = None
    args = sys.argv[1:]
    i = 0
    while i < len(args):
        if args[i] == "--watch" and i + 1 < len(args):
            watch_interval = int(args[i + 1])
            i += 2
        elif args[i] == "--duration" and i + 1 < len(args):
            duration = int(args[i + 1])
            i += 2
        elif args[i] == "--ip" and i + 1 < len(args):
            global VM_IP
            VM_IP = args[i + 1]
            global SSH_BASE
            SSH_BASE[3] = f"{VM_USER}@{VM_IP}"
            i += 2
        else:
            i += 1

    if watch_interval:
        print(csv_header())
        start = time.time()
        prev = None
        iteration = 0
        while True:
            snap = collect_snapshot()
            print(csv_line(snap, prev))
            prev = snap
            iteration += 1
            if duration and (time.time() - start) >= duration:
                break
            time.sleep(watch_interval)
    else:
        snap = collect_snapshot()
        print(json.dumps(snap, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
