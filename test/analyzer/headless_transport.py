#!/usr/bin/env python3
"""Assert continuous per-SSRC transport for headless SFU soak artifacts.

The headless runner intentionally does not decode its deterministic RTP
payloads.  This analyzer therefore proves only that every announced publisher
stream continued to produce and reach every subscribed peer.  Missing rows and
short evidence remain failures; they are never converted to zero-valued media
quality metrics.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any


SCHEMA_VERSION = "rtc-headless-transport-continuity/v1"
MAX_SNAPSHOT_GAP_SECONDS = 2.5


def _read_jsonl(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    if not path.is_file():
        return rows
    with path.open("r", encoding="utf-8-sig") as handle:
        for line_number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            try:
                value = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"{path}:{line_number}: {exc}") from exc
            if not isinstance(value, dict):
                raise ValueError(f"{path}:{line_number}: expected an object")
            rows.append(value)
    return rows


def _continuity_required(scenario: dict[str, Any]) -> bool:
    excluded = (
        "lifecycle_mode",
        "slow_receiver_index",
        "stop_udp_receiver_index",
        "reconnect_client_index",
        "reconnect_all_at_seconds",
        "media_toggles",
    )
    return not any(scenario.get(key) not in (None, [], {}) for key in excluded)


def _minimum_duration_seconds(scenario: dict[str, Any]) -> float:
    configured = scenario.get("transport_min_duration_seconds")
    if configured is not None:
        return float(configured)
    duration = float(scenario["duration_seconds"])
    # Login/join happens inside the runner deadline.  Retain the same explicit
    # 59/29-minute tolerance used by the native long-run gate. Short scenarios
    # include serial login/join/subscribe setup inside their wall-clock budget,
    # so retain ten seconds while still requiring at least 110/120 seconds of
    # continuous per-SSRC evidence in the standard smoke topology.
    grace = 60.0 if duration >= 3600 else 30.0 if duration >= 1800 else 10.0
    return max(1.0, duration - grace)


def _stream_summary(
    rows: list[dict[str, Any]],
    *,
    direction: str,
    user_id: int,
    ssrc: int,
    stream_type: str,
    minimum_duration: float,
) -> dict[str, Any]:
    packet_field = "packets_sent" if direction == "send" else "packets_received"
    selected = [
        row for row in rows
        if row.get("direction") == direction
        and int(row.get("ssrc") or 0) == ssrc
        and str(row.get("stream_type") or "") == stream_type
    ]
    timestamps = [int(row.get("monotonic_timestamp_us") or 0) for row in selected]
    packets = [int(row.get(packet_field) or 0) for row in selected]
    nonzero_indices = [index for index, value in enumerate(packets) if value > 0]
    coverage_seconds = (
        (timestamps[-1] - timestamps[0]) / 1_000_000.0
        if len(timestamps) >= 2 else None
    )
    active_coverage_seconds = (
        (timestamps[nonzero_indices[-1]] - timestamps[nonzero_indices[0]]) / 1_000_000.0
        if len(nonzero_indices) >= 2 else None
    )
    zero_indices = [index for index, value in enumerate(packets) if value <= 0]
    minimum_windows = max(1, math.floor(minimum_duration) - 2)
    # Find the longest uninterrupted non-zero evidence window. Login, serial
    # subscribe setup and the final partial snapshot may consume only the
    # explicit duration grace; they cannot punch holes inside the accepted
    # 59/29-minute window. A zero row or a missing >2.5 s snapshot splits the
    # window even when later counters resume with accumulated packets.
    segments: list[dict[str, Any]] = []
    segment_start: int | None = None
    previous_timestamp: int | None = None
    for index, (timestamp, packet_count) in enumerate(zip(timestamps, packets)):
        gap_seconds = (
            (timestamp - previous_timestamp) / 1_000_000.0
            if previous_timestamp is not None else None
        )
        continues = (
            packet_count > 0
            and segment_start is not None
            and gap_seconds is not None
            and 0.0 <= gap_seconds <= MAX_SNAPSHOT_GAP_SECONDS
        )
        if packet_count > 0 and (segment_start is None or not continues):
            if segment_start is not None:
                end = index - 1
                segments.append({
                    "start_index": segment_start,
                    "end_index": end,
                    "rows": end - segment_start + 1,
                    "coverage_seconds": (
                        timestamps[end] - timestamps[segment_start]
                    ) / 1_000_000.0,
                })
            segment_start = index
        elif packet_count <= 0 and segment_start is not None:
            end = index - 1
            segments.append({
                "start_index": segment_start,
                "end_index": end,
                "rows": end - segment_start + 1,
                "coverage_seconds": (
                    timestamps[end] - timestamps[segment_start]
                ) / 1_000_000.0,
            })
            segment_start = None
        previous_timestamp = timestamp
    if segment_start is not None:
        end = len(timestamps) - 1
        segments.append({
            "start_index": segment_start,
            "end_index": end,
            "rows": end - segment_start + 1,
            "coverage_seconds": (
                timestamps[end] - timestamps[segment_start]
            ) / 1_000_000.0,
        })
    longest = max(
        segments,
        key=lambda item: (item["coverage_seconds"], item["rows"]),
        default=None,
    )
    longest_coverage = longest["coverage_seconds"] if longest else None
    longest_rows = longest["rows"] if longest else 0
    continuity_window_pass = bool(
        longest_coverage is not None
        and longest_coverage >= minimum_duration
        and longest_rows >= minimum_windows
    )
    passed = bool(
        len(selected) >= minimum_windows
        and continuity_window_pass
    )
    return {
        "user_id": user_id,
        "ssrc": ssrc,
        "stream_type": stream_type,
        "direction": direction,
        "rows": len(selected),
        "minimum_rows": minimum_windows,
        "coverage_seconds": coverage_seconds,
        "active_coverage_seconds": active_coverage_seconds,
        "longest_continuous_coverage_seconds": longest_coverage,
        "longest_continuous_rows": longest_rows,
        "continuity_window_start_index": (
            longest["start_index"] if longest else None
        ),
        "continuity_window_end_index": longest["end_index"] if longest else None,
        "maximum_snapshot_gap_seconds": MAX_SNAPSHOT_GAP_SECONDS,
        "minimum_duration_seconds": minimum_duration,
        "zero_windows": len(zero_indices),
        "zero_window_indices": zero_indices,
        "zero_windows_valid": continuity_window_pass,
        "continuity_window_pass": continuity_window_pass,
        "packets_total": sum(packets),
        "pass": passed,
    }


def analyze_transport_continuity(
    run_dir: Path, scenario: dict[str, Any] | None = None
) -> dict[str, Any]:
    if scenario is None:
        config_path = run_dir / "config.json"
        if not config_path.is_file():
            return {
                "schema_version": SCHEMA_VERSION,
                "status": "missing",
                "pass": False,
                "reason": "config.json is missing",
            }
        scenario = json.loads(config_path.read_text(encoding="utf-8-sig"))
    if not _continuity_required(scenario):
        return {
            "schema_version": SCHEMA_VERSION,
            "status": "not_applicable",
            "pass": True,
            "reason": "scenario intentionally contains impairment, reconnect, toggle or churn",
        }

    client_dirs = sorted(
        (path for path in run_dir.glob("client-*") if path.is_dir()),
        key=lambda path: int(path.name.rsplit("-", 1)[-1]),
    )
    expected_users = int(scenario["users"])
    if len(client_dirs) != expected_users:
        return {
            "schema_version": SCHEMA_VERSION,
            "status": "missing",
            "pass": False,
            "reason": f"expected {expected_users} client directories, found {len(client_dirs)}",
        }

    clients: list[dict[str, Any]] = []
    publishers: list[dict[str, Any]] = []
    issues: list[str] = []
    for client_dir in client_dirs:
        events = _read_jsonl(client_dir / "events.jsonl")
        qos = _read_jsonl(client_dir / "qos.jsonl")
        login = next(
            (row for row in events if row.get("event_name") == "login_success"), None
        )
        user_id = int(login.get("user_id") or 0) if login else 0
        if user_id <= 0:
            issues.append(f"{client_dir.name}: login_success user_id is missing")
        client = {
            "name": client_dir.name,
            "user_id": user_id,
            "events": events,
            "qos": qos,
        }
        clients.append(client)
        for event in events:
            if event.get("event_name") != "publish_begin":
                continue
            ssrc = int(event.get("ssrc") or 0)
            stream_type = str(event.get("stream_type") or "")
            if ssrc > 0 and stream_type in {"audio", "camera", "screen"}:
                publishers.append({
                    "user_id": user_id,
                    "ssrc": ssrc,
                    "stream_type": stream_type,
                    "client": client_dir.name,
                })

    unique_publishers = {
        (item["user_id"], item["ssrc"], item["stream_type"]): item
        for item in publishers
    }
    publishers = list(unique_publishers.values())
    expected_publisher_streams = (
        int(scenario["publishers"])
        + 2 * int(scenario["video_publishers"])
    )
    if len(publishers) != expected_publisher_streams:
        issues.append(
            f"expected {expected_publisher_streams} publisher streams, found {len(publishers)}"
        )

    minimum_duration = _minimum_duration_seconds(scenario)
    stream_checks: list[dict[str, Any]] = []
    qos_by_user = {client["user_id"]: client["qos"] for client in clients}
    for publisher in publishers:
        stream_checks.append(_stream_summary(
            qos_by_user.get(publisher["user_id"], []),
            direction="send",
            user_id=publisher["user_id"],
            ssrc=publisher["ssrc"],
            stream_type=publisher["stream_type"],
            minimum_duration=minimum_duration,
        ))
        for receiver in clients:
            if receiver["user_id"] == publisher["user_id"]:
                continue
            stream_checks.append(_stream_summary(
                receiver["qos"],
                direction="receive",
                user_id=receiver["user_id"],
                ssrc=publisher["ssrc"],
                stream_type=publisher["stream_type"],
                minimum_duration=minimum_duration,
            ))

    failed_checks = [check for check in stream_checks if not check["pass"]]
    result = not issues and bool(stream_checks) and not failed_checks
    return {
        "schema_version": SCHEMA_VERSION,
        "status": "evaluated" if stream_checks else "missing",
        "pass": result,
        "scenario": scenario.get("name"),
        "minimum_duration_seconds": minimum_duration,
        "publisher_streams": len(publishers),
        "expected_publisher_streams": expected_publisher_streams,
        "stream_checks": len(stream_checks),
        "failed_stream_checks": len(failed_checks),
        "issues": issues,
        "checks": stream_checks,
        "failures": failed_checks,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = analyze_transport_continuity(args.run_dir)
    output = args.output or args.run_dir / "transport-continuity.json"
    output.write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    print(f"HEADLESS_CONTINUITY={'PASS' if result.get('pass') else 'FAIL'}")
    print(output)
    return 0 if result.get("pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())
