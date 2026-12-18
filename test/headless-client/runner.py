#!/usr/bin/env python3
"""Headless WeMeet SFU transport/concurrency runner.

This runner exercises the real TCP meeting protocol and RTP-over-UDP routing
without creating Qt widgets.  Its deterministic RTP payloads are transport
load, not decoded media quality evidence; codec/render quality remains covered
by the two-client TestAutomation executable.
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import html
import json
import os
import re
import socket
import statistics
import struct
import sys
import threading
import time
import uuid
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

TEST_DIR = Path(__file__).resolve().parents[1]
if str(TEST_DIR) not in sys.path:
    sys.path.insert(0, str(TEST_DIR))

from weemeet_proto import (  # noqa: E402
    LOGIN_RS, LOGIN_SUCCESS, MEETING_CREATE_RS, MEETING_JOIN_RS,
    UDP_PORT, lookup_server_ip, pack_heartbeat_ping, pack_login_rq,
    pack_meeting_create_rq, pack_meeting_end_rq, pack_meeting_exit_rq,
    pack_meeting_join_rq, pack_meeting_subscribe_rq, random_ssrc,
    recv_until_type, send_packet,
)
from analyzer.headless_transport import analyze_transport_continuity  # noqa: E402


PT_OPUS, PT_H264, PT_SCREEN = 96, 97, 98
STREAM_NAMES = {PT_OPUS: "audio", PT_H264: "camera", PT_SCREEN: "screen"}


def load_scenario(path: Path) -> dict[str, Any]:
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    required = ("name", "users")
    missing = [key for key in required if key not in data]
    if missing:
        raise ValueError(f"scenario missing fields: {', '.join(missing)}")
    users = int(data["users"])
    # One native subscribe request carries at most ten publisher IDs. This
    # runner subscribes every client to every peer, so eleven total users is
    # the largest topology it can represent without silently omitting streams.
    if not 2 <= users <= 11:
        raise ValueError("users must be in [2, 11]")
    lifecycle_mode = data.get("lifecycle_mode")
    if lifecycle_mode is not None:
        if lifecycle_mode not in ("graceful_churn", "abnormal_exit"):
            raise ValueError("unsupported lifecycle_mode")
        if not 1 <= int(data.get("cycles", 0)) <= 10000:
            raise ValueError("lifecycle cycles must be in [1, 10000]")
        return data
    required = ("publishers", "video_publishers", "duration_seconds")
    missing = [key for key in required if key not in data]
    if missing:
        raise ValueError(f"scenario missing fields: {', '.join(missing)}")
    if not 1 <= int(data["publishers"]) <= users:
        raise ValueError("publishers must be in [1, users]")
    if not 0 <= int(data["video_publishers"]) <= int(data["publishers"]):
        raise ValueError("video_publishers must be in [0, publishers]")
    if not 1 <= int(data["duration_seconds"]) <= 24 * 60 * 60:
        raise ValueError("duration_seconds must be in [1, 86400]")
    if ("require_server_forward_evidence" in data
            and not isinstance(data["require_server_forward_evidence"], bool)):
        raise ValueError("require_server_forward_evidence must be boolean")
    for key in ("slow_receiver_index", "stop_udp_receiver_index", "reconnect_client_index"):
        if key in data and not 0 <= int(data[key]) < users:
            raise ValueError(f"{key} must be in [0, users)")
    if "slow_receiver_index" in data and int(data.get("slow_receiver_ms", 0)) <= 0:
        raise ValueError("slow_receiver_ms must be positive")
    if "reconnect_client_index" in data:
        reconnect_at = float(data.get("reconnect_at_seconds", -1))
        if not 0 <= reconnect_at < int(data["duration_seconds"]):
            raise ValueError("reconnect_at_seconds must be inside the scenario duration")
    if "reconnect_all_at_seconds" in data:
        if "reconnect_client_index" in data:
            raise ValueError("single-client and all-client reconnect cannot be combined")
        reconnect_all_at = float(data["reconnect_all_at_seconds"])
        if not 0 <= reconnect_all_at < int(data["duration_seconds"]):
            raise ValueError("reconnect_all_at_seconds must be inside the scenario duration")
        if not 0 <= int(data.get("reconnect_all_pause_ms", 0)) <= 120000:
            raise ValueError("reconnect_all_pause_ms must be in [0, 120000]")
        if not 1 <= float(data.get("reconnect_retry_seconds", 30)) <= 120:
            raise ValueError("reconnect_retry_seconds must be in [1, 120]")
    for toggle in data.get("media_toggles", []):
        if not isinstance(toggle, dict):
            raise ValueError("media_toggles entries must be objects")
        if not 0 <= int(toggle.get("client_index", -1)) < users:
            raise ValueError("media toggle client_index must be in [0, users)")
        if toggle.get("stream_type") not in STREAM_NAMES.values():
            raise ValueError("media toggle stream_type is unsupported")
        if not isinstance(toggle.get("enabled"), bool):
            raise ValueError("media toggle enabled must be boolean")
        if not 0 <= float(toggle.get("at_seconds", -1)) < int(data["duration_seconds"]):
            raise ValueError("media toggle at_seconds must be inside the scenario duration")
    return data


def load_accounts(count: int) -> list[dict[str, str]]:
    raw = os.environ.get("WEMEET_HEADLESS_ACCOUNTS_JSON", "").strip()
    if raw:
        accounts = json.loads(raw)
    else:
        accounts = [
            {"account": os.environ.get("WEMEET_TEST_ACCOUNT_HOST", ""),
             "password": os.environ.get("WEMEET_TEST_PASSWORD_HOST", "")},
            {"account": os.environ.get("WEMEET_TEST_ACCOUNT_GUEST", ""),
             "password": os.environ.get("WEMEET_TEST_PASSWORD_GUEST", "")},
        ]
    if not isinstance(accounts, list) or len(accounts) < count:
        raise RuntimeError(f"need {count} accounts in WEMEET_HEADLESS_ACCOUNTS_JSON")
    result = []
    for index, item in enumerate(accounts[:count]):
        account = str(item.get("account", "")).strip()
        password = str(item.get("password", ""))
        if not account or not password:
            raise RuntimeError(f"headless account {index} is incomplete")
        result.append({"account": account, "password": password})
    return result


def pack_rtp(pt: int, sequence: int, timestamp: int, ssrc: int, payload: bytes) -> bytes:
    return struct.pack("!BBHII", 0x80, 0x80 | pt, sequence & 0xFFFF,
                       timestamp & 0xFFFFFFFF, ssrc & 0xFFFFFFFF) + payload


def publisher_stream_plan(
    client_index: int, ssrcs: dict[str, int], scenario: dict[str, Any]
) -> list[tuple[int, int, float, int]]:
    """Return the streams that a headless publisher sends.

    The SFU starts every receiver on the high simulcast layer and only moves to
    the low layer after fresh RTCP receiver reports.  This transport runner does
    not synthesize RR, so publishing only the low SSRC would count video at the
    sender while delivering no video to subscribers.  Use the registered high
    SSRCs so a baseline transport run actually exercises video forwarding.
    """
    if client_index >= int(scenario["publishers"]):
        return []
    streams = [
        (ssrcs["audio"], PT_OPUS, float(scenario.get("audio_pps", 50)), 3)
    ]
    if client_index < int(scenario["video_publishers"]):
        streams.extend([
            (ssrcs["camera_high"], PT_H264,
             float(scenario.get("camera_fps", 10)),
             int(scenario.get("camera_payload_bytes", 600))),
            (ssrcs["screen_high"], PT_SCREEN,
             float(scenario.get("screen_fps", 5)),
             int(scenario.get("screen_payload_bytes", 900))),
        ])
    return streams


class JsonlWriter:
    def __init__(self, path: Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        self._handle = path.open("w", encoding="utf-8", buffering=1)
        self._lock = threading.Lock()

    def write(self, value: dict[str, Any]) -> None:
        with self._lock:
            self._handle.write(json.dumps(value, ensure_ascii=False, separators=(",", ":")) + "\n")

    def close(self) -> None:
        with self._lock:
            self._handle.close()


def _process_resources() -> dict[str, Any]:
    """Return current-process resource values without optional dependencies."""
    result: dict[str, Any] = {
        "rss_bytes": None,
        "thread_count": None,
        "open_file_descriptors": None,
        "descriptor_scope": None,
    }
    if os.name == "nt":
        from ctypes import wintypes

        class ProcessMemoryCounters(ctypes.Structure):
            _fields_ = [
                ("cb", wintypes.DWORD),
                ("PageFaultCount", wintypes.DWORD),
                ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t),
            ]

        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        kernel32.GetCurrentProcess.restype = wintypes.HANDLE
        kernel32.GetProcessHandleCount.argtypes = [wintypes.HANDLE,
                                                    ctypes.POINTER(wintypes.DWORD)]
        kernel32.GetProcessHandleCount.restype = wintypes.BOOL
        psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.c_void_p,
                                               wintypes.DWORD]
        psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
        process = kernel32.GetCurrentProcess()
        counters = ProcessMemoryCounters()
        counters.cb = ctypes.sizeof(counters)
        if psapi.GetProcessMemoryInfo(process, ctypes.byref(counters), counters.cb):
            result["rss_bytes"] = int(counters.WorkingSetSize)
        handles = wintypes.DWORD()
        if kernel32.GetProcessHandleCount(process, ctypes.byref(handles)):
            result["open_file_descriptors"] = int(handles.value)
            result["descriptor_scope"] = "process_handles"
        # Python creates one native thread per threading.Thread on Windows. The
        # value is deliberately labelled as runtime threads rather than an OS
        # process-wide enumeration when no external process library is present.
        result["thread_count"] = threading.active_count()
        result["thread_count_scope"] = "python_runtime"
        return result

    statm = Path("/proc/self/statm")
    if statm.is_file():
        values = statm.read_text(encoding="ascii").split()
        if len(values) >= 2:
            result["rss_bytes"] = int(values[1]) * int(os.sysconf("SC_PAGE_SIZE"))
    status = Path("/proc/self/status")
    if status.is_file():
        for line in status.read_text(encoding="ascii", errors="replace").splitlines():
            if line.startswith("Threads:"):
                result["thread_count"] = int(line.split(":", 1)[1].strip())
                result["thread_count_scope"] = "process_threads"
                break
    fd_dir = Path("/proc/self/fd")
    if fd_dir.is_dir():
        result["open_file_descriptors"] = sum(1 for _ in fd_dir.iterdir())
        result["descriptor_scope"] = "process_fds"
    return result


def _host_udp_counters() -> dict[str, int | None]:
    """Read host-scoped UDP error counters; unavailable values stay null."""
    if os.name == "nt":
        from ctypes import wintypes

        class MibUdpStats(ctypes.Structure):
            _fields_ = [
                ("dwInDatagrams", wintypes.DWORD),
                ("dwNoPorts", wintypes.DWORD),
                ("dwInErrors", wintypes.DWORD),
                ("dwOutDatagrams", wintypes.DWORD),
                ("dwNumAddrs", wintypes.DWORD),
            ]

        stats = MibUdpStats()
        if ctypes.windll.iphlpapi.GetUdpStatisticsEx(ctypes.byref(stats), socket.AF_INET) == 0:
            return {"udp_rx_errors": int(stats.dwInErrors), "udp_kernel_drops": None}
        return {"udp_rx_errors": None, "udp_kernel_drops": None}

    snmp = Path("/proc/net/snmp")
    if snmp.is_file():
        udp_lines = [
            line.split()[1:] for line in snmp.read_text(
                encoding="ascii", errors="replace").splitlines()
            if line.startswith("Udp:")
        ]
        if len(udp_lines) >= 2 and len(udp_lines[-2]) == len(udp_lines[-1]):
            values = dict(zip(udp_lines[-2], (int(value) for value in udp_lines[-1])))
            return {
                "udp_rx_errors": values.get("InErrors"),
                "udp_kernel_drops": values.get("RcvbufErrors"),
            }
    return {"udp_rx_errors": None, "udp_kernel_drops": None}


class ResourceSampler:
    def __init__(self, path: Path) -> None:
        self._writer = JsonlWriter(path)
        self._previous_wall = time.monotonic()
        self._previous_cpu = time.process_time()
        self._previous_udp = _host_udp_counters()
        self._previous_client: dict[int, dict[str, int]] = {}
        self.sample_count = 0

    def snapshot(self, clients: list["HeadlessClient"]) -> None:
        now_wall = time.monotonic()
        now_cpu = time.process_time()
        elapsed = now_wall - self._previous_wall
        cpu_percent = None
        if elapsed > 0:
            cpu_percent = (
                (now_cpu - self._previous_cpu) / elapsed / max(1, os.cpu_count() or 1) * 100.0
            )
        resources = _process_resources()
        host_udp = _host_udp_counters()
        udp_deltas: dict[str, int | None] = {}
        for field in ("udp_rx_errors", "udp_kernel_drops"):
            current = host_udp.get(field)
            previous = self._previous_udp.get(field)
            udp_deltas[field] = (
                current - previous
                if current is not None and previous is not None and current >= previous else None
            )

        client_sockets = []
        for client in clients:
            current = client.socket_diagnostics()
            previous = self._previous_client.get(client.index, {})
            deltas = {}
            for field in ("recv_calls", "recv_timeouts", "recv_errors", "invalid_packets"):
                deltas[field] = current[field] - previous.get(field, 0)
            client_sockets.append({**current, **{f"{key}_delta": value
                                                   for key, value in deltas.items()}})
            self._previous_client[client.index] = {
                key: int(current[key])
                for key in ("recv_calls", "recv_timeouts", "recv_errors", "invalid_packets")
            }

        missing_fields = [
            key for key, value in {
                "cpu_percent": cpu_percent,
                "rss_bytes": resources.get("rss_bytes"),
                "thread_count": resources.get("thread_count"),
                "open_file_descriptors": resources.get("open_file_descriptors"),
                **udp_deltas,
            }.items() if value is None
        ]
        self._writer.write({
            "schema_version": "rtc-resource/v1",
            "event_name": "resource_snapshot",
            "wall_timestamp_ms": time.time_ns() // 1_000_000,
            "monotonic_timestamp_us": time.monotonic_ns() // 1000,
            "delta_seconds": elapsed,
            "scope": "process_and_host",
            "cpu_percent": cpu_percent,
            "cpu_percent_scope": "logical_cpu_capacity",
            **resources,
            **udp_deltas,
            "udp_counter_scope": "host",
            "client_sockets": client_sockets,
            "missing_fields": missing_fields,
        })
        self.sample_count += 1
        self._previous_wall = now_wall
        self._previous_cpu = now_cpu
        self._previous_udp = host_udp

    def close(self) -> None:
        self._writer.close()


@dataclass
class Counters:
    packets: int = 0
    bytes: int = 0


@dataclass
class HeadlessClient:
    index: int
    account: dict[str, str]
    server_ip: str
    tcp_port: int
    udp_port: int
    run_id: str
    artifact_dir: Path
    stop_event: threading.Event
    tcp: socket.socket | None = None
    udp: socket.socket | None = None
    user_id: int = 0
    user_name: str = ""
    meeting_id: int = 0
    ssrcs: dict[str, int] = field(default_factory=dict)
    counters: dict[tuple[int, str, int], Counters] = field(
        default_factory=lambda: defaultdict(Counters))
    first_sent: set[int] = field(default_factory=set)
    first_received: set[int] = field(default_factory=set)
    lock: threading.Lock = field(default_factory=threading.Lock)
    transport_generation: int = 0
    reconnect_count: int = 0
    reconnect_sent_baseline: int = 0
    reconnect_received_baseline: int = 0
    disabled_streams: set[str] = field(default_factory=set)
    toggle_off_baselines: dict[str, int] = field(default_factory=dict)
    toggle_resume_baselines: dict[str, int] = field(default_factory=dict)
    toggle_samples: list[dict[str, Any]] = field(default_factory=list)
    recv_calls: int = 0
    recv_timeouts: int = 0
    recv_errors: int = 0
    invalid_packets: int = 0
    receiver_loop_max_gap_ms: float = 0.0
    receiver_loop_last_monotonic: float | None = None

    def __post_init__(self) -> None:
        self.events = JsonlWriter(self.artifact_dir / "events.jsonl")
        self.qos = JsonlWriter(self.artifact_dir / "qos.jsonl")
        self.ssrcs = {
            "audio": random_ssrc(), "camera_low": random_ssrc(),
            "camera_high": random_ssrc(), "screen_low": random_ssrc(),
            "screen_high": random_ssrc(),
        }

    def event(self, name: str, result: str = "success", **fields: Any) -> None:
        payload = {
            "schema_version": "rtc-event/v1", "test_run_id": self.run_id,
            "room_id": self.meeting_id or None, "session_id": f"headless-{self.index}",
            "user_id": self.user_id or None, "ssrc": fields.pop("ssrc", None),
            "stream_type": fields.pop("stream_type", None),
            "direction": fields.pop("direction", None), "event_name": name,
            "event": name, "monotonic_timestamp_us": time.monotonic_ns() // 1000,
            "wall_timestamp_ms": time.time_ns() // 1_000_000,
            "timestamp_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "result": result, "error_code": fields.pop("error_code", None),
            "app_version": "headless-transport/v1", "protocol_version": 1,
            "role": "headless", **fields,
        }
        self.events.write(payload)

    def connect_and_login(self) -> None:
        self.transport_generation += 1
        self.event("process_started")
        self.tcp = socket.create_connection((self.server_ip, self.tcp_port), timeout=10)
        self.tcp.settimeout(10)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("0.0.0.0", 0))
        self.udp.settimeout(0.2)
        self.event("login_begin", "begin")
        send_packet(self.tcp, pack_login_rq(self.account["account"], self.account["password"]))
        response = recv_until_type(self.tcp, LOGIN_RS, timeout=10)
        if response is None or response["result"] != LOGIN_SUCCESS:
            raise RuntimeError(f"client {self.index} login failed")
        self.user_id, self.user_name = int(response["userId"]), str(response["userName"])
        self.event("login_success")

    @property
    def local_udp_port(self) -> int:
        if self.udp is None:
            raise RuntimeError("UDP socket is not ready")
        return int(self.udp.getsockname()[1])

    def media_fields(self) -> tuple[int, int, int, int, int]:
        return tuple(self.ssrcs[key] for key in (
            "audio", "camera_low", "camera_high", "screen_low", "screen_high"
        ))

    def create_meeting(self) -> int:
        assert self.tcp is not None
        self.event("join_begin", "begin", join_mode="create")
        send_packet(self.tcp, pack_meeting_create_rq(
            self.user_id, self.user_name, self.local_udp_port, *self.media_fields()))
        response = recv_until_type(self.tcp, MEETING_CREATE_RS, timeout=10)
        if response is None or response.get("result") != 0:
            raise RuntimeError("headless meeting create failed")
        self.meeting_id = int(response["meetingId"])
        self.event("join_success", join_mode="create")
        return self.meeting_id

    def join_meeting(self, meeting_id: int) -> None:
        assert self.tcp is not None
        self.meeting_id = meeting_id
        self.event("join_begin", "begin", join_mode="join")
        send_packet(self.tcp, pack_meeting_join_rq(
            self.user_id, self.user_name, meeting_id, self.local_udp_port,
            *self.media_fields()))
        response = recv_until_type(self.tcp, MEETING_JOIN_RS, timeout=10)
        if response is None or response.get("result") != 0:
            raise RuntimeError(f"headless meeting join failed for client {self.index}")
        self.event("join_success", join_mode="join")

    def subscribe(self, publisher_ids: list[int]) -> None:
        assert self.tcp is not None
        self.event("subscribe_begin", "begin", publisher_count=len(publisher_ids))
        send_packet(self.tcp, pack_meeting_subscribe_rq(
            self.user_id, self.meeting_id, publisher_ids))

    def receiver_loop(self, stop_reading: bool = False, slow_ms: int = 0,
                      generation: int | None = None) -> None:
        assert self.udp is not None
        expected_generation = self.transport_generation if generation is None else generation
        while (not self.stop_event.is_set()
               and self.transport_generation == expected_generation):
            loop_now = time.monotonic()
            with self.lock:
                if self.receiver_loop_last_monotonic is not None:
                    self.receiver_loop_max_gap_ms = max(
                        self.receiver_loop_max_gap_ms,
                        (loop_now - self.receiver_loop_last_monotonic) * 1000.0,
                    )
                self.receiver_loop_last_monotonic = loop_now
            if stop_reading:
                self.stop_event.wait(0.1)
                continue
            udp = self.udp
            if udp is None:
                break
            with self.lock:
                self.recv_calls += 1
            try:
                packet, _ = udp.recvfrom(65536)
            except socket.timeout:
                with self.lock:
                    self.recv_timeouts += 1
                continue
            except OSError:
                with self.lock:
                    self.recv_errors += 1
                break
            if len(packet) < 12 or packet[0] >> 6 != 2:
                with self.lock:
                    self.invalid_packets += 1
                continue
            pt, ssrc = packet[1] & 0x7F, struct.unpack_from("!I", packet, 8)[0]
            with self.lock:
                counter = self.counters[(ssrc, "receive", pt)]
                counter.packets += 1
                counter.bytes += len(packet)
                first = ssrc not in self.first_received
                self.first_received.add(ssrc)
            if first:
                self.event("first_rtp_received", ssrc=ssrc,
                           stream_type=STREAM_NAMES.get(pt, "unknown"), direction="receive")
            if slow_ms > 0:
                self.stop_event.wait(slow_ms / 1000.0)

    def socket_diagnostics(self) -> dict[str, Any]:
        with self.lock:
            result: dict[str, Any] = {
                "client_index": self.index,
                "user_id": self.user_id or None,
                "recv_calls": self.recv_calls,
                "recv_timeouts": self.recv_timeouts,
                "recv_errors": self.recv_errors,
                "invalid_packets": self.invalid_packets,
                "receiver_loop_max_gap_ms": self.receiver_loop_max_gap_ms,
                "socket_rcvbuf_bytes": None,
                "socket_sndbuf_bytes": None,
                "local_udp_port": None,
            }
            udp = self.udp
        if udp is not None:
            try:
                result["socket_rcvbuf_bytes"] = udp.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)
                result["socket_sndbuf_bytes"] = udp.getsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF)
                result["local_udp_port"] = int(udp.getsockname()[1])
            except OSError:
                pass
        return result

    def send_stream(self, ssrc: int, pt: int, packets_per_second: float,
                    payload_size: int, generation: int | None = None) -> None:
        assert self.udp is not None
        expected_generation = self.transport_generation if generation is None else generation
        sequence, timestamp = 0, 0
        interval = 1.0 / packets_per_second
        timestamp_step = round((48000 if pt == PT_OPUS else 90000) * interval)
        payload = (b"\xF8\xFF\xFE" if pt == PT_OPUS
                   else b"\x65" + bytes(max(0, payload_size - 1)))
        stream = STREAM_NAMES[pt]
        self.event("publish_begin", "begin", ssrc=ssrc,
                   stream_type=stream, direction="send")
        deadline = time.monotonic()
        while (not self.stop_event.is_set()
               and self.transport_generation == expected_generation):
            with self.lock:
                stream_disabled = stream in self.disabled_streams
            if stream_disabled:
                deadline = time.monotonic() + interval
                self.stop_event.wait(interval)
                continue
            packet = pack_rtp(pt, sequence, timestamp, ssrc, payload)
            udp = self.udp
            if udp is None:
                break
            try:
                udp.sendto(packet, (self.server_ip, self.udp_port))
            except OSError:
                break
            with self.lock:
                counter = self.counters[(ssrc, "send", pt)]
                counter.packets += 1
                counter.bytes += len(packet)
                first = ssrc not in self.first_sent
                self.first_sent.add(ssrc)
            if first:
                self.event("first_rtp_sent", ssrc=ssrc,
                           stream_type=stream, direction="send")
            sequence += 1
            timestamp += timestamp_step
            deadline += interval
            self.stop_event.wait(max(0.0, deadline - time.monotonic()))

    def stream_sent_packets(self, stream: str) -> int:
        with self.lock:
            return sum(
                value.packets
                for (_ssrc, direction, pt), value in self.counters.items()
                if direction == "send" and STREAM_NAMES.get(pt) == stream
            )

    def set_stream_enabled(self, stream: str, enabled: bool) -> None:
        if stream not in STREAM_NAMES.values():
            raise ValueError(f"unsupported stream toggle: {stream}")
        packets = self.stream_sent_packets(stream)
        with self.lock:
            if enabled:
                self.disabled_streams.discard(stream)
                off_baseline = self.toggle_off_baselines.pop(stream, None)
                if off_baseline is not None:
                    self.toggle_samples.append({
                        "stream_type": stream,
                        "packets_during_disabled": packets - off_baseline,
                    })
                self.toggle_resume_baselines[stream] = packets
            else:
                self.disabled_streams.add(stream)
                self.toggle_off_baselines[stream] = packets
        self.event("media_on" if enabled else "media_off", "success",
                   stream_type=stream, direction="send")

    def packet_totals(self) -> tuple[int, int]:
        with self.lock:
            sent = sum(value.packets for (_ssrc, direction, _pt), value in self.counters.items()
                       if direction == "send")
            received = sum(value.packets for (_ssrc, direction, _pt), value in self.counters.items()
                           if direction == "receive")
        return sent, received

    def disconnect_transport(self) -> None:
        self.transport_generation += 1
        for sock in (self.udp, self.tcp):
            if sock:
                try:
                    sock.close()
                except OSError:
                    pass
        self.udp = None
        self.tcp = None

    def snapshot(self, previous: dict[tuple[int, str, int], Counters]) -> None:
        with self.lock:
            current = {key: Counters(value.packets, value.bytes)
                       for key, value in self.counters.items()}
        for key, value in current.items():
            old = previous.get(key, Counters())
            ssrc, direction, pt = key
            packet_delta, byte_delta = value.packets - old.packets, value.bytes - old.bytes
            row = {
                "schema_version": "rtc-qos/v1", "event_name": "qos_snapshot",
                "test_run_id": self.run_id, "room_id": self.meeting_id,
                "session_id": f"headless-{self.index}", "user_id": self.user_id,
                "ssrc": ssrc, "stream_type": STREAM_NAMES.get(pt, "unknown"),
                "direction": direction, "role": "headless",
                "wall_timestamp_ms": time.time_ns() // 1_000_000,
                "monotonic_timestamp_us": time.monotonic_ns() // 1000,
                "packets_sent": packet_delta if direction == "send" else None,
                "packets_received": packet_delta if direction == "receive" else None,
                "send_bitrate_bps": byte_delta * 8 if direction == "send" else None,
                "recv_bitrate_bps": byte_delta * 8 if direction == "receive" else None,
                "network_packet_loss_rate": None, "post_recovery_loss_rate": None,
                "rtt_ms": None, "jitter_ms": None,
                "missing_fields": ["network_packet_loss_rate", "post_recovery_loss_rate",
                                   "rtt_ms", "jitter_ms"],
            }
            self.qos.write(row)
        previous.clear()
        previous.update(current)

    def close(self, creator: bool = False, graceful: bool = True) -> None:
        try:
            if graceful and self.tcp and self.meeting_id:
                self.event("leave_begin", "begin")
                packet = (pack_meeting_end_rq(self.user_id, self.meeting_id) if creator
                          else pack_meeting_exit_rq(self.user_id, self.meeting_id))
                send_packet(self.tcp, packet)
                self.event("leave_end")
            elif not graceful:
                self.event("abnormal_exit", "success", error_code="transport_closed")
        except OSError:
            self.event("leave_end", "failed", error_code="socket_closed")
        for sock in (self.udp, self.tcp):
            if sock:
                try:
                    sock.close()
                except OSError:
                    pass
        self.events.close()
        self.qos.close()


def write_report(run_dir: Path, scenario: dict[str, Any], clients: list[HeadlessClient],
                 elapsed: float, error: str | None) -> dict[str, Any]:
    client_results = []
    publisher_count = int(scenario["publishers"])
    stop_receiver_index = scenario.get("stop_udp_receiver_index")
    slow_receiver_index = scenario.get("slow_receiver_index")
    impaired_indices = {
        int(value) for value in (stop_receiver_index, slow_receiver_index)
        if value is not None
    }
    for client in clients:
        sent_by_client = sum(
            value.packets for (_ssrc, direction, _pt), value in client.counters.items()
            if direction == "send"
        )
        received_by_client = sum(
            value.packets for (_ssrc, direction, _pt), value in client.counters.items()
            if direction == "receive"
        )
        expects_send = client.index < publisher_count
        expects_receive = publisher_count > 1 or client.index >= publisher_count
        if client.index == stop_receiver_index:
            expects_receive = False
        passed = ((not expects_send or sent_by_client > 0)
                  and (not expects_receive or received_by_client > 0))
        client_results.append({
            "client_index": client.index,
            "user_id": client.user_id,
            "packets_sent": sent_by_client,
            "packets_received": received_by_client,
            "receive_impairment": (
                "stopped" if client.index == stop_receiver_index else
                "slow" if client.index == slow_receiver_index else None),
            "reconnect_count": client.reconnect_count,
            "packets_sent_after_reconnect": (
                sent_by_client - client.reconnect_sent_baseline
                if client.reconnect_count else None),
            "packets_received_after_reconnect": (
                received_by_client - client.reconnect_received_baseline
                if client.reconnect_count else None),
            "stream_toggles": client.toggle_samples,
            "unclosed_stream_toggles": sorted(client.toggle_off_baselines),
            "packets_sent_after_toggle_resume": {
                stream: sum(
                    value.packets
                    for (_ssrc, direction, pt), value in client.counters.items()
                    if direction == "send" and STREAM_NAMES.get(pt) == stream
                ) - baseline
                for stream, baseline in client.toggle_resume_baselines.items()
            },
            "pass": passed,
        })
        if client.reconnect_count:
            row = client_results[-1]
            row["pass"] = (row["pass"] and row["packets_sent_after_reconnect"] > 0
                           and row["packets_received_after_reconnect"] > 0)
        if (client.toggle_samples or client.toggle_resume_baselines
                or client.toggle_off_baselines):
            row = client_results[-1]
            row["pass"] = bool(
                row["pass"]
                and not row["unclosed_stream_toggles"]
                and all(sample["packets_during_disabled"] <= 1
                        for sample in client.toggle_samples)
                and all(value > 0 for value in row["packets_sent_after_toggle_resume"].values())
            )
    sent = sum(row["packets_sent"] for row in client_results)
    received = sum(row["packets_received"] for row in client_results)
    normal_receive_counts = [
        row["packets_received"] for row in client_results
        if row["client_index"] not in impaired_indices and row["packets_received"] > 0
    ]
    isolation: dict[str, Any]
    if impaired_indices and normal_receive_counts:
        normal_median = float(statistics.median(normal_receive_counts))
        normal_min = min(normal_receive_counts)
        min_ratio = normal_min / normal_median if normal_median else None
        isolation = {
            "status": "evaluated",
            "pass": min_ratio is not None and min_ratio >= 0.9,
            "impaired_client_indices": sorted(impaired_indices),
            "normal_receiver_count": len(normal_receive_counts),
            "normal_packets_median": normal_median,
            "normal_packets_min": normal_min,
            "normal_min_ratio_of_median": min_ratio,
            "threshold": 0.9,
        }
    elif impaired_indices:
        isolation = {"status": "not_evaluated", "pass": False,
                     "reason": "no normal receiver packet evidence"}
    else:
        isolation = {"status": "not_applicable", "pass": True}
    try:
        continuity = analyze_transport_continuity(run_dir, scenario)
    except (OSError, TypeError, ValueError, json.JSONDecodeError) as exc:
        continuity = {
            "schema_version": "rtc-headless-transport-continuity/v1",
            "status": "invalid",
            "pass": False,
            "reason": str(exc),
        }
    (run_dir / "transport-continuity.json").write_text(
        json.dumps(continuity, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    result = ("PASS" if error is None and all(row["pass"] for row in client_results)
              and isolation["pass"] and continuity["pass"] else "FAIL")
    resource_rows = []
    resource_path = run_dir / "resources.jsonl"
    if resource_path.is_file():
        resource_rows = [
            json.loads(line) for line in resource_path.read_text(
                encoding="utf-8-sig").splitlines() if line.strip()
        ]
    socket_rows = [
        socket_row
        for row in resource_rows
        for socket_row in row.get("client_sockets", [])
        if isinstance(socket_row, dict)
    ]
    resource_evidence = {
        "path": "resources.jsonl",
        "samples": len(resource_rows),
        "cpu_percent_max": max(
            (float(row["cpu_percent"]) for row in resource_rows
             if isinstance(row.get("cpu_percent"), (int, float))),
            default=None,
        ),
        "rss_bytes_max": max(
            (int(row["rss_bytes"]) for row in resource_rows
             if isinstance(row.get("rss_bytes"), (int, float))),
            default=None,
        ),
        "thread_count_max": max(
            (int(row["thread_count"]) for row in resource_rows
             if isinstance(row.get("thread_count"), (int, float))),
            default=None,
        ),
        "open_file_descriptors_max": max(
            (int(row["open_file_descriptors"]) for row in resource_rows
             if isinstance(row.get("open_file_descriptors"), (int, float))),
            default=None,
        ),
        "socket_rcvbuf_bytes_min": min(
            (int(row["socket_rcvbuf_bytes"]) for row in socket_rows
             if isinstance(row.get("socket_rcvbuf_bytes"), (int, float))),
            default=None,
        ),
        "socket_sndbuf_bytes_min": min(
            (int(row["socket_sndbuf_bytes"]) for row in socket_rows
             if isinstance(row.get("socket_sndbuf_bytes"), (int, float))),
            default=None,
        ),
        "recv_calls_total": sum(int(row.get("recv_calls_delta") or 0)
                                for row in socket_rows),
        "recv_timeouts_total": sum(int(row.get("recv_timeouts_delta") or 0)
                                   for row in socket_rows),
        "recv_errors_total": sum(int(row.get("recv_errors_delta") or 0)
                                 for row in socket_rows),
        "invalid_packets_total": sum(int(row.get("invalid_packets_delta") or 0)
                                     for row in socket_rows),
        "receiver_loop_max_gap_ms": max(
            (float(row["receiver_loop_max_gap_ms"]) for row in socket_rows
             if isinstance(row.get("receiver_loop_max_gap_ms"), (int, float))),
            default=None,
        ),
        "udp_rx_errors_total": sum(
            int(row.get("udp_rx_errors") or 0) for row in resource_rows
        ) if any(row.get("udp_rx_errors") is not None for row in resource_rows) else None,
        "udp_kernel_drops_total": sum(
            int(row.get("udp_kernel_drops") or 0) for row in resource_rows
        ) if any(row.get("udp_kernel_drops") is not None for row in resource_rows) else None,
        "missing_fields": sorted({
            str(field) for row in resource_rows for field in row.get("missing_fields", [])
        }),
    }
    summary = {
        "schema_version": "rtc-headless-summary/v1", "test_run_id": run_dir.name,
        "scenario": scenario["name"], "result": result, "error": error,
        "users": len(clients), "duration_seconds": elapsed,
        "packets_sent": sent, "packets_received": received,
        "clients": client_results,
        "receiver_isolation": isolation,
        "transport_continuity": continuity,
        "resource_evidence": resource_evidence,
        "scope": (
            "real signaling and low-rate deterministic RTP/UDP SFU routing; "
            "production codec, render quality and bitrate capacity not evaluated"
        ),
        "missing_metrics": [
            "decode_fps", "render_fps", "objective_media_quality",
            "production_codec_bitrate_capacity",
        ],
    }
    (run_dir / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    with (run_dir / "metrics.csv").open("w", encoding="utf-8-sig", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=("metric", "value"))
        writer.writeheader()
        for key in ("users", "duration_seconds", "packets_sent", "packets_received"):
            writer.writerow({"metric": key, "value": summary[key]})
        for row in client_results:
            writer.writerow({"metric": f"client_{row['client_index']}_packets_sent",
                             "value": row["packets_sent"]})
            writer.writerow({"metric": f"client_{row['client_index']}_packets_received",
                             "value": row["packets_received"]})
    document = f"""<!doctype html><html><head><meta charset='utf-8'><title>WeMeet Headless</title></head>
<body><h1>WeMeet Headless transport report</h1><h2>{html.escape(result)}</h2>
<pre>{html.escape(json.dumps(summary, ensure_ascii=False, indent=2))}</pre></body></html>"""
    (run_dir / "report.html").write_text(document, encoding="utf-8")
    return summary


def percentile(values: list[float], percent: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    position = (len(ordered) - 1) * percent / 100.0
    lower = int(position)
    upper = min(lower + 1, len(ordered) - 1)
    fraction = position - lower
    return ordered[lower] * (1.0 - fraction) + ordered[upper] * fraction


def write_lifecycle_report(run_dir: Path, scenario: dict[str, Any], elapsed: float,
                           samples: list[dict[str, Any]], error: str | None) -> dict[str, Any]:
    successful = [sample for sample in samples if sample["result"] == "PASS"]
    latencies = [float(sample["duration_ms"]) for sample in successful]
    expected = int(scenario["cycles"])
    result = "PASS" if error is None and len(successful) == expected else "FAIL"
    summary = {
        "schema_version": "rtc-headless-lifecycle-summary/v1",
        "test_run_id": run_dir.name,
        "scenario": scenario["name"],
        "lifecycle_mode": scenario["lifecycle_mode"],
        "result": result,
        "error": error,
        "cycles_expected": expected,
        "cycles_completed": len(successful),
        "cycles_failed": len(samples) - len(successful),
        "duration_seconds": elapsed,
        "cycle_duration_ms": {
            "p50": percentile(latencies, 50),
            "p95": percentile(latencies, 95),
            "p99": percentile(latencies, 99),
            "max": max(latencies) if latencies else None,
        },
        "samples": samples,
        "scope": "real TCP meeting lifecycle and server disconnect cleanup; media quality not evaluated",
        "missing_metrics": ["decode_fps", "render_fps", "objective_media_quality"],
    }
    (run_dir / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    with (run_dir / "metrics.csv").open("w", encoding="utf-8-sig", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=("cycle", "client_index", "result",
                                                     "duration_ms", "error"))
        writer.writeheader()
        writer.writerows(samples)
    document = f"""<!doctype html><html><head><meta charset='utf-8'><title>WeMeet Headless Lifecycle</title></head>
<body><h1>WeMeet Headless lifecycle report</h1><h2>{html.escape(result)}</h2>
<pre>{html.escape(json.dumps(summary, ensure_ascii=False, indent=2))}</pre></body></html>"""
    (run_dir / "report.html").write_text(document, encoding="utf-8")
    return summary


def run_lifecycle(scenario: dict[str, Any], run_dir: Path, server_ip: str, tcp_port: int,
                  udp_port: int, accounts: list[dict[str, str]]) -> dict[str, Any]:
    run_id = run_dir.name
    run_dir.mkdir(parents=True, exist_ok=False)
    (run_dir / "config.json").write_text(
        json.dumps({**scenario, "test_run_id": run_id, "server_ip": server_ip,
                    "tcp_port": tcp_port, "udp_port": udp_port}, indent=2) + "\n",
        encoding="utf-8")
    stop_event = threading.Event()
    creator = HeadlessClient(0, accounts[0], server_ip, tcp_port, udp_port,
                             run_id, run_dir / "creator", stop_event)
    samples: list[dict[str, Any]] = []
    started = time.monotonic()
    fatal_error: str | None = None
    meeting_id = 0
    try:
        creator.connect_and_login()
        meeting_id = creator.create_meeting()
        cycles = int(scenario["cycles"])
        interval = max(0.0, float(scenario.get("cycle_interval_ms", 50)) / 1000.0)
        graceful = scenario["lifecycle_mode"] == "graceful_churn"
        for cycle in range(cycles):
            account_index = 1 + cycle % (len(accounts) - 1)
            participant = HeadlessClient(
                account_index, accounts[account_index], server_ip, tcp_port, udp_port,
                run_id, run_dir / f"cycle-{cycle:04d}", stop_event)
            cycle_started = time.monotonic()
            sample = {"cycle": cycle, "client_index": account_index,
                      "result": "FAIL", "duration_ms": 0.0, "error": None}
            try:
                participant.connect_and_login()
                participant.join_meeting(meeting_id)
                participant.close(graceful=graceful)
                sample["result"] = "PASS"
            except Exception as exc:
                sample["error"] = str(exc)
                try:
                    participant.close(graceful=False)
                except Exception:
                    pass
            sample["duration_ms"] = round((time.monotonic() - cycle_started) * 1000.0, 3)
            samples.append(sample)
            if creator.tcp and cycle % 10 == 0:
                send_packet(creator.tcp, pack_heartbeat_ping(creator.user_id, meeting_id))
            if interval:
                stop_event.wait(interval)
    except Exception as exc:
        fatal_error = str(exc)
    finally:
        try:
            creator.close(creator=True)
        except Exception as exc:
            if fatal_error is None:
                fatal_error = f"creator cleanup failed: {exc}"
    return write_lifecycle_report(
        run_dir, scenario, time.monotonic() - started, samples, fatal_error)


def run(scenario: dict[str, Any], run_dir: Path, server_ip: str, tcp_port: int,
        udp_port: int, accounts: list[dict[str, str]]) -> dict[str, Any]:
    run_id = run_dir.name
    run_dir.mkdir(parents=True, exist_ok=False)
    (run_dir / "config.json").write_text(
        json.dumps({**scenario, "test_run_id": run_id, "server_ip": server_ip,
                    "tcp_port": tcp_port, "udp_port": udp_port}, indent=2) + "\n",
        encoding="utf-8")
    stop_event = threading.Event()
    clients = [HeadlessClient(index, account, server_ip, tcp_port, udp_port,
                              run_id, run_dir / f"client-{index}", stop_event)
               for index, account in enumerate(accounts)]
    threads: list[threading.Thread] = []
    snapshots: list[dict[tuple[int, str, int], Counters]] = [dict() for _ in clients]
    resource_sampler = ResourceSampler(run_dir / "resources.jsonl")
    started = time.monotonic()
    error: str | None = None
    reconnected = False
    toggle_schedule = sorted(
        scenario.get("media_toggles", []), key=lambda item: float(item["at_seconds"]))
    next_toggle = 0

    def start_transport_threads(client: HeadlessClient) -> None:
        generation = client.transport_generation
        thread = threading.Thread(
            target=client.receiver_loop,
            kwargs={
                "stop_reading": client.index == scenario.get("stop_udp_receiver_index"),
                "slow_ms": int(scenario.get("slow_receiver_ms", 0))
                           if client.index == scenario.get("slow_receiver_index") else 0,
                "generation": generation,
            }, daemon=True)
        thread.start()
        threads.append(thread)
        for stream in publisher_stream_plan(client.index, client.ssrcs, scenario):
            thread = threading.Thread(
                target=client.send_stream, args=(*stream, generation), daemon=True)
            thread.start()
            threads.append(thread)

    def reconnect_client(client: HeadlessClient, meeting_id: int,
                         user_ids: list[int], scope: str,
                         retry_seconds: float = 10.0,
                         prepared: bool = False) -> None:
        if not prepared:
            client.event("reconnect_begin", "begin", reconnect_scope=scope)
            (client.reconnect_sent_baseline,
             client.reconnect_received_baseline) = client.packet_totals()
            client.disconnect_transport()
        deadline = time.monotonic() + retry_seconds
        last_error: Exception | None = None
        while time.monotonic() < deadline:
            try:
                client.connect_and_login()
                client.join_meeting(meeting_id)
                client.subscribe([user_id for user_id in user_ids
                                  if user_id != client.user_id])
                client.reconnect_count += 1
                client.event("reconnect_success", reconnect_scope=scope)
                start_transport_threads(client)
                return
            except Exception as exc:
                last_error = exc
                client.disconnect_transport()
                stop_event.wait(0.5)
        raise RuntimeError(
            f"client {client.index} reconnect failed after {retry_seconds}s: {last_error}")
    try:
        for client in clients:
            client.connect_and_login()
        meeting_id = clients[0].create_meeting()
        for client in clients[1:]:
            client.join_meeting(meeting_id)
        user_ids = [client.user_id for client in clients]
        for client in clients:
            client.subscribe([user_id for user_id in user_ids if user_id != client.user_id])
            start_transport_threads(client)
        duration = int(scenario["duration_seconds"])
        next_snapshot = time.monotonic() + 1.0
        while time.monotonic() - started < duration:
            now = time.monotonic()
            elapsed = now - started
            while (next_toggle < len(toggle_schedule)
                   and elapsed >= float(toggle_schedule[next_toggle]["at_seconds"])):
                toggle = toggle_schedule[next_toggle]
                clients[int(toggle["client_index"])].set_stream_enabled(
                    str(toggle["stream_type"]), bool(toggle["enabled"]))
                next_toggle += 1
            reconnect_index = scenario.get("reconnect_client_index")
            reconnect_at = float(scenario.get("reconnect_at_seconds", -1))
            if (not reconnected and reconnect_index is not None and reconnect_at >= 0
                    and now - started >= reconnect_at):
                client = clients[int(reconnect_index)]
                client.event("reconnect_begin", "begin", reconnect_scope="single")
                (client.reconnect_sent_baseline,
                 client.reconnect_received_baseline) = client.packet_totals()
                client.disconnect_transport()
                stop_event.wait(float(scenario.get("reconnect_pause_ms", 500)) / 1000.0)
                reconnect_client(client, meeting_id, user_ids, "single", prepared=True)
                reconnected = True
            reconnect_all_at = float(scenario.get("reconnect_all_at_seconds", -1))
            if (not reconnected and reconnect_all_at >= 0
                    and now - started >= reconnect_all_at):
                clients[0].event("reconnect_group_ready", "begin",
                                 reconnect_scope="all")
                for client in clients:
                    client.event("reconnect_begin", "begin", reconnect_scope="all")
                    (client.reconnect_sent_baseline,
                     client.reconnect_received_baseline) = client.packet_totals()
                    client.disconnect_transport()
                stop_event.wait(float(scenario.get("reconnect_all_pause_ms", 0)) / 1000.0)
                retry_seconds = float(scenario.get("reconnect_retry_seconds", 30))
                for client in clients:
                    reconnect_client(client, meeting_id, user_ids, "all", retry_seconds,
                                     prepared=True)
                reconnected = True
            if now >= next_snapshot:
                for client, previous in zip(clients, snapshots):
                    client.snapshot(previous)
                    if client.tcp:
                        send_packet(client.tcp, pack_heartbeat_ping(client.user_id, meeting_id))
                resource_sampler.snapshot(clients)
                next_snapshot += 1.0
            stop_event.wait(min(0.2, max(0.0, next_snapshot - time.monotonic())))
    except Exception as exc:
        error = str(exc)
    finally:
        stop_event.set()
        for thread in threads:
            thread.join(timeout=2)
        for client, previous in zip(clients, snapshots):
            try:
                client.snapshot(previous)
            except Exception:
                pass
        try:
            resource_sampler.snapshot(clients)
        except Exception as exc:
            if error is None:
                error = f"resource sampling failed: {exc}"
        for client in reversed(clients):
            try:
                client.close(creator=client.index == 0)
            except Exception:
                pass
        resource_sampler.close()
    return write_report(run_dir, scenario, clients, time.monotonic() - started, error)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenario", type=Path, required=True)
    parser.add_argument("--artifact-root", type=Path,
                        default=TEST_DIR / "artifacts" / "headless")
    parser.add_argument("--server-ip", default=lookup_server_ip())
    parser.add_argument("--tcp-port", type=int, default=int(os.environ.get("WEMEET_TCP_PORT", "8080")))
    parser.add_argument("--udp-port", type=int, default=int(os.environ.get("WEMEET_UDP_PORT", str(UDP_PORT))))
    parser.add_argument("--run-id", default="")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument(
        "--server-evidence-orchestrated",
        action="store_true",
        help=argparse.SUPPRESS,
    )
    args = parser.parse_args()
    scenario = load_scenario(args.scenario)
    if args.run_id and not re.fullmatch(r"[A-Za-z0-9._-]{1,80}", args.run_id):
        raise SystemExit("--run-id must contain only letters, digits, dot, underscore or dash")
    if args.dry_run:
        print(json.dumps({"status": "valid", "scenario": scenario["name"],
                          "users": scenario["users"]}, ensure_ascii=False))
        return 0
    if (scenario.get("require_server_forward_evidence")
            and not args.server_evidence_orchestrated):
        parser.error(
            "this scenario requires server journal evidence; run it through "
            "test/run_headless_isolated.ps1"
        )
    accounts = load_accounts(int(scenario["users"]))
    run_id = (args.run_id or
              time.strftime("%Y%m%d-%H%M%S") + "-" + uuid.uuid4().hex[:8])
    if scenario.get("lifecycle_mode"):
        summary = run_lifecycle(scenario, args.artifact_root / run_id, args.server_ip,
                                args.tcp_port, args.udp_port, accounts)
    else:
        summary = run(scenario, args.artifact_root / run_id, args.server_ip,
                      args.tcp_port, args.udp_port, accounts)
    print(f"HEADLESS={summary['result']}")
    print(args.artifact_root / run_id / "report.html")
    return 0 if summary["result"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
