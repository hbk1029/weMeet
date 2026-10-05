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
import re
import shlex

VM_IP = os.environ.get("WEMEET_VM_IP", "192.168.0.103")
VM_USER = os.environ.get("WEMEET_VM_USER", "hbk")
TCP_PORT = int(os.environ.get("WEMEET_TCP_PORT", "8080"))
UDP_PORT = int(os.environ.get("WEMEET_UDP_PORT", "8081"))
SRV_BIN = "WeMeetServer"
SSH_BASE = [
    "ssh", "-o", "BatchMode=yes",
    "-o", "StrictHostKeyChecking=accept-new",
    "-o", "ConnectTimeout=5",
    f"{VM_USER}@{VM_IP}",
]
MYSQL_LOGIN_PATH = os.environ.get("WEMEET_MYSQL_LOGIN_PATH", "")
if MYSQL_LOGIN_PATH and not re.fullmatch(r"[A-Za-z0-9_-]+", MYSQL_LOGIN_PATH):
    raise ValueError("WEMEET_MYSQL_LOGIN_PATH must contain only letters, digits, _ or -")


def ssh(cmd, timeout=15):
    """Run command on VM, return stdout string."""
    env = {**os.environ}
    r = subprocess.run(
        SSH_BASE + [cmd],
        capture_output=True, text=True, timeout=timeout, env=env,
    )
    return r.stdout.strip()


def mysql_status(variable):
    """Read one MySQL status value when an explicit login path is configured."""
    if not MYSQL_LOGIN_PATH:
        return ""
    login_path = shlex.quote(f"--login-path={MYSQL_LOGIN_PATH}")
    query = shlex.quote(f"SHOW STATUS LIKE '{variable}'")
    return ssh(f"mysql {login_path} -N -B -e {query} 2>/dev/null")


def mysql_status_value(output):
    """Extract a tab-separated MySQL status value, returning -1 on failure."""
    try:
        return int(output.rsplit("\t", 1)[1])
    except (IndexError, ValueError):
        return -1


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
    out = ssh(f"ss -tn state established '( sport = :{TCP_PORT} )' 2>/dev/null | tail -n +2 | wc -l")
    stats["tcp_connections"] = int(out.strip()) if out.strip() else 0

    # 6. TCP listen queue
    out = ssh(f"ss -tln sport = :{TCP_PORT} 2>/dev/null")
    stats["tcp_listen"] = out if out else "N/A"

    # 7. UDP receive queue
    out = ssh(f"ss -uln sport = :{UDP_PORT} 2>/dev/null")
    stats["udp_listen"] = out if out else "N/A"

    # 8. Network error counters
    out = ssh("netstat -su 2>/dev/null | grep -E 'packet receive errors|receive buffer errors|send buffer errors' || true")
    stats["udp_errors"] = out.replace("\n", " | ") if out else "N/A"

    # 9. System load
    out = ssh("cat /proc/loadavg 2>/dev/null")
    stats["loadavg"] = out if out else "N/A"

    # 10. MySQL metrics are opt-in. Configure WEMEET_MYSQL_LOGIN_PATH to enable.
    stats["mysql_threads_connected"] = mysql_status_value(mysql_status("Threads_connected"))
    stats["mysql_questions"] = mysql_status_value(mysql_status("Questions"))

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
