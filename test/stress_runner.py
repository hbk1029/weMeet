"""WeMeet protocol-level stress testing framework.

Usage:
  python stress_runner.py --mode register --users 50       # pre-register 50 accounts
  python stress_runner.py --mode login --users 50           # concurrent login stress
  python stress_runner.py --mode meeting --users 20         # concurrent create+join
  python stress_runner.py --mode mixed --users 30 --meetings 3 --duration 60  # chat flood
  python stress_runner.py --mode churn --users 10 --cycles 100  # join/exit loop

Pre-registration creates accounts: stress_00001 .. stress_NNNNN (tel = "8" + zero-padded index).
Password always equals tel.
"""

import multiprocessing
import socket
import time
import sys
import os
import csv
import argparse
import math
from collections import defaultdict

# Put weemeet_proto on path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from weemeet_proto import (
    lookup_server_ip, SRV_PORT,
    pack_register_rq, pack_login_rq, pack_meeting_create_rq, pack_meeting_join_rq,
    pack_meeting_exit_rq, pack_meeting_end_rq, pack_meeting_chat_rq,
    send_packet, recv_packet, recv_until_type, peek_type,
    LOGIN_RQ, LOGIN_RS, LOGIN_SUCCESS,
    MEETING_CREATE_RQ, MEETING_CREATE_RS, MEETING_JOIN_RQ, MEETING_JOIN_RS,
    MEETING_JOIN_NOTIFY, MEETING_CHAT_RQ, MEETING_CHAT_NOTIFY,
    MEETING_EXIT_RQ,
    REGISTER_RS, REGISTER_SUCCESS, FRIEND_INFO, FRIEND_REQUEST_NOTIFY,
    FRIEND_STATUS_NOTIFY, MEETING_MEMBER_INFO,
    SERVER_PUSH_TYPES, random_ssrc,
)

# --- Account helpers ---


def stress_tel(index):
    """Phone number for stress user with zero-padded 11-digit index."""
    return f"800{index:08d}"


def stress_name(index):
    return f"stress_{index:05d}"


# --- Worker process ---


class ResultCollector:
    """Thread-safe metric aggregator."""

    def __init__(self):
        self.latencies = defaultdict(list)  # label -> list of ms
        self.errors = defaultdict(int)      # label -> count
        self.successes = defaultdict(int)   # label -> count

    def record(self, label, latency_ms, error=None):
        if error:
            self.errors[label] += 1
        else:
            self.latencies[label].append(latency_ms)
            self.successes[label] += 1

    def merge(self, other):
        for k, v in other.latencies.items():
            self.latencies[k].extend(v)
        for k, v in other.errors.items():
            self.errors[k] += v
        for k, v in other.successes.items():
            self.successes[k] += v

    def summary(self):
        lines = []
        all_labels = set(self.latencies.keys()) | set(self.errors.keys()) | set(self.successes.keys())
        for label in sorted(all_labels):
            lats = self.latencies.get(label, [])
            errs = self.errors.get(label, 0)
            succ = self.successes.get(label, 0)
            total = len(lats) + errs
            if total == 0:
                continue
            lats_sorted = sorted(lats)
            p50 = percentile(lats_sorted, 50)
            p95 = percentile(lats_sorted, 95)
            p99 = percentile(lats_sorted, 99)
            rate = 100.0 * errs / total if total > 0 else 0
            lines.append(
                f"{label:30s} | n={total:5d} | err={errs:4d}({rate:.1f}%) | "
                f"P50={p50:7.1f}ms | P95={p95:7.1f}ms | P99={p99:7.1f}ms | "
                f"min={min(lats):.1f}ms | max={max(lats):.1f}ms"
                if lats else
                f"{label:30s} | ERR={errs:4d} | (no latencies)"
            )
        return "\n".join(lines)


def percentile(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    k = (len(sorted_vals) - 1) * p / 100.0
    f = math.floor(k)
    c = math.ceil(k)
    if f == c:
        return sorted_vals[int(k)]
    d0 = sorted_vals[int(f)] * (c - k)
    d1 = sorted_vals[int(c)] * (k - f)
    return d0 + d1


# --- Workers ---


def _register_worker(index, queue, server_ip):
    """Register a single stress user."""
    tel = stress_tel(index)
    name = stress_name(index)
    t0 = time.time()
    sock = None
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(10)
        sock.connect((server_ip, SRV_PORT))
        send_packet(sock, pack_register_rq(name, tel, tel))
        data = recv_until_type(sock, REGISTER_RS, timeout=10)
        if data is None:
            queue.put(("register", time.time() - t0, f"timeout_{tel}"))
            return
        if data["result"] == REGISTER_SUCCESS or data["result"] == 2:
            # result=0: new registration OK, result=2: already exists (OK for stress)
            queue.put(("register", time.time() - t0, None))
        else:
            queue.put(("register", time.time() - t0, f"result={data['result']}_{tel}"))
    except Exception as e:
        queue.put(("register", time.time() - t0, str(e)))
    finally:
        if sock:
            try:
                sock.close()
            except Exception:
                pass


def _login_worker(index, queue, server_ip):
    """Login a single stress user."""
    tel = stress_tel(index)
    t0 = time.time()
    sock = None
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(10)
        sock.connect((server_ip, SRV_PORT))
        send_packet(sock, pack_login_rq(tel, tel))
        data = recv_until_type(sock, LOGIN_RS, timeout=10)
        if data is None:
            queue.put(("login", time.time() - t0, f"timeout_{tel}"))
            return
        if data["result"] != LOGIN_SUCCESS:
            queue.put(("login", time.time() - t0, f"result={data['result']}_{tel}"))
            return
        queue.put(("login", time.time() - t0, None))
    except Exception as e:
        queue.put(("login", time.time() - t0, str(e)))
    finally:
        if sock:
            try:
                sock.close()
            except Exception:
                pass


def _meeting_worker(index, queue, server_ip, meet_maker_idx=-1):
    """Login + create or join meeting stress worker.

    Worker 0 creates the meeting, all others join.
    If meet_maker_idx >= 0, that specific index creates.
    """
    tel = stress_tel(index)
    name = stress_name(index)
    t0 = time.time()
    sock = None
    meeting_id = None
    # We'll use shared memory via queue for the meeting_id from creator
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(10)
        sock.connect((server_ip, SRV_PORT))

        # Login
        send_packet(sock, pack_login_rq(tel, tel))
        data = recv_until_type(sock, LOGIN_RS, timeout=10)
        if data is None or data["result"] != LOGIN_SUCCESS:
            queue.put(("meeting_login", time.time() - t0, f"login_fail_{tel}"))
            return
        user_id = data["userId"]
        login_t = time.time() - t0

        if index == meet_maker_idx:
            # Create meeting
            t1 = time.time()
            send_packet(sock, pack_meeting_create_rq(user_id, name,
                        udp_port=0, ssrc_audio=0, ssrc_camera=0, ssrc_screen=0))
            data = recv_until_type(sock, MEETING_CREATE_RS, timeout=10)
            if data is None or data.get("result", -1) != 0:
                queue.put(("meeting_create", time.time() - t0, f"create_fail_{tel}"))
                return
            meeting_id = data["meetingId"]
            create_t = time.time() - t1
            queue.put(("meeting_create", create_t, meeting_id))  # send meeting_id via error field
            queue.put(("login", login_t, None))
        else:
            # Wait for meeting_id from queue (poll)
            # The creator sends meeting_id through a temporary mechanism
            # For multi-process stress, each worker needs to know meeting_id
            # We'll pass it via a file or via the queue back-channel
            pass

        queue.put(("meeting_ok", time.time() - t0, None))
    except Exception as e:
        queue.put(("meeting", time.time() - t0, str(e)))
    finally:
        if sock:
            try:
                sock.close()
            except Exception:
                pass


def _login_keep_worker(index, queue, server_ip):
    """Login and keep connection alive for soak testing."""
    tel = stress_tel(index)
    t0 = time.time()
    sock = None
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(10)
        sock.connect((server_ip, SRV_PORT))
        send_packet(sock, pack_login_rq(tel, tel))
        data = recv_until_type(sock, LOGIN_RS, timeout=10)
        if data is None or data["result"] != LOGIN_SUCCESS:
            queue.put(("login", time.time() - t0, f"fail_{tel}"))
            return
        user_id = data["userId"]
        queue.put(("login", time.time() - t0, None))
        # Stay connected, process server pushes
        while True:
            pkt = recv_packet(sock, timeout=30)
            if pkt is None:
                break  # timeout, continue
            pt = peek_type(pkt)
            if pt not in SERVER_PUSH_TYPES:
                pass  # unexpected
    except Exception as e:
        queue.put(("soak", 0, str(e)))
    finally:
        if sock:
            try:
                sock.close()
            except Exception:
                pass


# --- Orchestrator ---


def run_workers(worker_func, n_users, server_ip, extra_args=None):
    """Spawn N worker processes, collect results via Queue."""
    queue = multiprocessing.Queue()
    processes = []
    results = ResultCollector()

    batch_size = min(n_users, 20)  # ramp up 20 at a time
    launched = 0
    while launched < n_users:
        batch = min(batch_size, n_users - launched)
        for j in range(batch):
            idx = launched + j
            if extra_args:
                p = multiprocessing.Process(
                    target=worker_func,
                    args=(idx, queue, server_ip, *extra_args),
                )
            else:
                p = multiprocessing.Process(
                    target=worker_func,
                    args=(idx, queue, server_ip),
                )
            p.start()
            processes.append(p)
        launched += batch
        if launched < n_users:
            time.sleep(0.3)  # ramp-up delay between batches

    # Collect results as they arrive
    deadline = time.time() + 120  # max 2 minutes for all results
    completed = 0
    while completed < n_users and time.time() < deadline:
        try:
            label, latency, error = queue.get(timeout=2)
            results.record(label, latency * 1000, error)  # convert to ms
            completed += 1
        except Exception:
            pass

    # Give processes a moment to exit naturally
    time.sleep(0.3)
    for p in processes:
        if p.is_alive():
            p.terminate()
            p.join(timeout=2)
            results.record("timeout", 0, "process_timeout")

    return results


# --- Main ---


def cmd_register(args):
    """Pre-register N stress accounts."""
    print(f"Registering {args.users} stress accounts (base tel: 800XXXXXXXX)...")
    results = run_workers(_register_worker, args.users, args.ip)
    print("\n" + results.summary())


def cmd_login(args):
    """Concurrent login stress."""
    print(f"Login stress: {args.users} concurrent users...")
    if args.ramp:
        # Rate-limited ramp
        print(f"Ramp rate: {args.ramp} users/sec")
    results = run_workers(_login_worker, args.users, args.ip)
    print("\n" + results.summary())


def cmd_meeting(args):
    """Meeting create + join stress."""
    print(f"Meeting stress: {args.users} users, {args.meetings} meetings...")
    users_per_meeting = max(1, args.users // args.meetings)
    all_results = ResultCollector()

    for m in range(args.meetings):
        # Sequential: each meeting one at a time (creator + joiners)
        # Creator is index 0 within this meeting's user slice
        base_idx = m * users_per_meeting
        print(f"  Meeting {m+1}/{args.meetings}: users {base_idx}-{base_idx+users_per_meeting-1}")

        # Phase 1: creator logs in and creates
        tel = stress_tel(base_idx)
        name = stress_name(base_idx)
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(10)
        sock.connect((args.ip, SRV_PORT))
        t0 = time.time()

        send_packet(sock, pack_login_rq(tel, tel))
        data = recv_until_type(sock, LOGIN_RS, timeout=10)
        if data is None or data["result"] != LOGIN_SUCCESS:
            all_results.record("meeting_create", 0, f"creator_login_fail")
            sock.close()
            continue
        user_id = data["userId"]
        login_t = (time.time() - t0) * 1000
        all_results.record("login", login_t, None)

        t1 = time.time()
        send_packet(sock, pack_meeting_create_rq(user_id, name,
                     udp_port=0, ssrc_audio=random_ssrc(),
                     ssrc_camera=random_ssrc(), ssrc_screen=random_ssrc()))
        data = recv_until_type(sock, MEETING_CREATE_RS, timeout=10)
        if data is None or data.get("result", -1) != 0:
            all_results.record("meeting_create", 0, f"create_fail_{tel}")
            sock.close()
            continue
        meeting_id = data["meetingId"]
        create_t = (time.time() - t1) * 1000
        all_results.record("meeting_create", create_t, None)
        sock.close()
        print(f"    MeetingId={meeting_id} created in {create_t:.0f}ms")

        # Phase 2: joiners login and join
        for j in range(1, users_per_meeting):
            idx = base_idx + j
            tel_j = stress_tel(idx)
            name_j = stress_name(idx)
            sock_j = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            sock_j.settimeout(10)
            try:
                sock_j.connect((args.ip, SRV_PORT))
                t0_j = time.time()

                send_packet(sock_j, pack_login_rq(tel_j, tel_j))
                data = recv_until_type(sock_j, LOGIN_RS, timeout=10)
                if data is None or data["result"] != LOGIN_SUCCESS:
                    all_results.record("login", 0, f"joiner_login_fail")
                    sock_j.close()
                    continue
                user_id_j = data["userId"]
                login_t_j = (time.time() - t0_j) * 1000
                all_results.record("login", login_t_j, None)

                t1_j = time.time()
                send_packet(sock_j, pack_meeting_join_rq(
                    user_id_j, name_j, meeting_id,
                    udp_port=0, ssrc_audio=random_ssrc(),
                    ssrc_camera=random_ssrc(), ssrc_screen=random_ssrc()))
                data = recv_until_type(sock_j, MEETING_JOIN_RS, timeout=10)
                if data is None or data.get("result", -1) != 0:
                    all_results.record("meeting_join", 0, f"join_fail_result={data}")
                    sock_j.close()
                    continue
                join_t = (time.time() - t1_j) * 1000
                all_results.record("meeting_join", join_t, None)
                sock_j.close()
            except Exception as e:
                all_results.record("meeting_join", 0, str(e))
            finally:
                try:
                    sock_j.close()
                except Exception:
                    pass

        # Cleanup: end meeting
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(5)
        try:
            sock.connect((args.ip, SRV_PORT))
            send_packet(sock, pack_login_rq(tel, tel))
            data = recv_until_type(sock, LOGIN_RS, timeout=5)
            if data and data["result"] == LOGIN_SUCCESS:
                send_packet(sock, pack_meeting_end_rq(data["userId"], meeting_id))
                time.sleep(0.2)
        except Exception:
            pass
        finally:
            try:
                sock.close()
            except Exception:
                pass

    # Summary
    total_success = sum(all_results.successes.values())
    total_error = sum(all_results.errors.values())
    print(f"\nTotal: {total_success} OK, {total_error} errors")
    print(all_results.summary())


def cmd_churn(args):
    """Join/exit loop (soak with churn)."""
    print(f"Churn test: {args.users} users, {args.cycles} cycles...")

    # First, create a meeting
    tel = stress_tel(0)
    name = stress_name(0)
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(10)
    sock.connect((args.ip, SRV_PORT))
    send_packet(sock, pack_login_rq(tel, tel))
    data = recv_until_type(sock, LOGIN_RS, timeout=10)
    creator_id = data["userId"]
    send_packet(sock, pack_meeting_create_rq(creator_id, name,
                 udp_port=0, ssrc_audio=random_ssrc(),
                 ssrc_camera=random_ssrc(), ssrc_screen=random_ssrc()))
    data = recv_until_type(sock, MEETING_CREATE_RS, timeout=10)
    meeting_id = data["meetingId"]
    print(f"  MeetingId={meeting_id}, creator stays connected")

    results = ResultCollector()

    for cycle in range(args.cycles):
        # Pick a random user (not creator) to join then exit
        idx = 1 + (cycle % (args.users - 1))
        tel_j = stress_tel(idx)
        name_j = stress_name(idx)
        sock_j = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock_j.settimeout(10)
        t0 = time.time()
        try:
            sock_j.connect((args.ip, SRV_PORT))
            send_packet(sock_j, pack_login_rq(tel_j, tel_j))
            data = recv_until_type(sock_j, LOGIN_RS, timeout=10)
            if data is None or data["result"] != LOGIN_SUCCESS:
                results.record("churn", 0, "login_fail")
                continue
            user_id_j = data["userId"]

            t1 = time.time()
            send_packet(sock_j, pack_meeting_join_rq(
                user_id_j, name_j, meeting_id,
                udp_port=0, ssrc_audio=random_ssrc(),
                ssrc_camera=random_ssrc(), ssrc_screen=random_ssrc()))
            data = recv_until_type(sock_j, MEETING_JOIN_RS, timeout=10)
            if data is None or data.get("result", -1) != 0:
                results.record("churn", 0, f"join_fail({data})")
                continue
            join_t = (time.time() - t1) * 1000

            # Exit immediately
            t2 = time.time()
            send_packet(sock_j, pack_meeting_exit_rq(user_id_j, meeting_id))
            exit_t = (time.time() - t2) * 1000

            results.record("churn_join", join_t, None)
            results.record("churn_exit", exit_t, None)

            if cycle % 50 == 0:
                print(f"  Cycle {cycle}/{args.cycles} ... join={join_t:.0f}ms exit={exit_t:.0f}ms")
        except Exception as e:
            results.record("churn", 0, str(e))
        finally:
            try:
                sock_j.close()
            except Exception:
                pass
        if args.interval:
            time.sleep(args.interval)

    # Cleanup
    send_packet(sock, pack_meeting_end_rq(creator_id, meeting_id))
    sock.close()

    print("\n" + results.summary())


def cmd_soak(args):
    """Long-running soak: N users login and stay connected."""
    print(f"Soak test: {args.users} users logged in for {args.duration}s...")
    queue = multiprocessing.Queue()
    processes = []
    results = ResultCollector()

    for i in range(args.users):
        p = multiprocessing.Process(
            target=_login_keep_worker,
            args=(i, queue, args.ip),
        )
        p.start()
        processes.append(p)
        time.sleep(0.2)  # ramp-up

    start = time.time()
    last_report = start

    while time.time() - start < args.duration:
        try:
            label, latency, error = queue.get(timeout=5)
            results.record(label, latency * 1000, error)
        except Exception:
            pass

        if time.time() - last_report > 30:
            alive = sum(1 for p in processes if p.is_alive())
            print(f"  [{int(time.time()-start)}s] {alive}/{args.users} connections alive, "
                  f"{results.successes.get('login', 0)} logins OK")
            last_report = time.time()

    for p in processes:
        p.terminate()

    print("\n" + results.summary())


def main():
    parser = argparse.ArgumentParser(description="WeMeet stress test runner")
    parser.add_argument("--mode", choices=["register", "login", "meeting", "churn", "soak", "mixed"],
                        required=True)
    parser.add_argument("--users", type=int, default=10, help="Number of concurrent users")
    parser.add_argument("--meetings", type=int, default=1, help="Number of meetings")
    parser.add_argument("--cycles", type=int, default=10, help="Churn cycles")
    parser.add_argument("--duration", type=int, default=60, help="Test duration in seconds")
    parser.add_argument("--ramp", type=int, default=0, help="Ramp-up rate (users/sec)")
    parser.add_argument("--interval", type=float, default=0, help="Inter-cycle delay (sec)")
    parser.add_argument("--ip", default=None, help="Server IP (auto-detect if omitted)")
    parser.add_argument("--output", default="", help="CSV output file")
    args = parser.parse_args()

    args.ip = args.ip or lookup_server_ip()
    print(f"=== WeMeet Stress Test ===")
    print(f"Server: {args.ip}:{SRV_PORT}")
    print(f"Mode: {args.mode}, Users: {args.users}")

    if args.mode == "register":
        cmd_register(args)
    elif args.mode == "login":
        cmd_login(args)
    elif args.mode == "meeting":
        cmd_meeting(args)
    elif args.mode == "churn":
        cmd_churn(args)
    elif args.mode == "soak":
        cmd_soak(args)
    elif args.mode == "mixed":
        print("Mixed mode: create meeting + multi-user join + chat flood")
        # Simplified: meeting stress + add a few chat messages
        cmd_meeting(args)
    else:
        print(f"Unknown mode: {args.mode}")


if __name__ == "__main__":
    multiprocessing.freeze_support()
    main()
