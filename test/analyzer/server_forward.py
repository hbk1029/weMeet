#!/usr/bin/env python3
"""Correlate headless publishers with SFU receive/forward telemetry windows."""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Any

PROJECT_ROOT = Path(__file__).resolve().parents[2]
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from test.analyzer.headless_transport import (  # noqa: E402
    _minimum_duration_seconds,
    _read_jsonl,
    _stream_summary,
)


SCHEMA_VERSION = "rtc-server-forward-evidence/v1"


def _normalize_stream(value: Any) -> str:
    stream = str(value or "")
    if stream.startswith("camera_"):
        return "camera"
    if stream.startswith("screen_"):
        return "screen"
    return stream


def analyze_server_forward(run_dir: Path) -> dict[str, Any]:
    config_path = run_dir / "config.json"
    if not config_path.is_file():
        return {"schema_version": SCHEMA_VERSION, "status": "missing", "pass": False,
                "reason": "config.json is missing"}
    scenario = json.loads(config_path.read_text(encoding="utf-8-sig"))
    server_events = _read_jsonl(run_dir / "server" / "events.jsonl")
    if not server_events:
        return {"schema_version": SCHEMA_VERSION, "status": "missing", "pass": False,
                "scenario": scenario.get("name"),
                "reason": "server/events.jsonl has no RTC telemetry"}

    clients: list[dict[str, Any]] = []
    publishers: dict[tuple[int, int, str], dict[str, Any]] = {}
    issues: list[str] = []
    for client_dir in sorted(
            (path for path in run_dir.glob("client-*") if path.is_dir()),
            key=lambda path: int(path.name.rsplit("-", 1)[-1])):
        events = _read_jsonl(client_dir / "events.jsonl")
        login = next((row for row in events if row.get("event_name") == "login_success"), None)
        user_id = int(login.get("user_id") or 0) if login else 0
        if user_id <= 0:
            issues.append(f"{client_dir.name}: login_success user_id is missing")
        clients.append({"name": client_dir.name, "user_id": user_id})
        for event in events:
            if event.get("event_name") != "publish_begin":
                continue
            ssrc = int(event.get("ssrc") or 0)
            stream_type = _normalize_stream(event.get("stream_type"))
            if user_id > 0 and ssrc > 0 and stream_type in {"audio", "camera", "screen"}:
                publishers[(user_id, ssrc, stream_type)] = {
                    "user_id": user_id, "ssrc": ssrc, "stream_type": stream_type,
                }

    minimum_duration = _minimum_duration_seconds(scenario)
    minimum_rows = max(1, math.floor(minimum_duration) - 2)
    receive_rows = []
    forward_rows = []
    socket_rows = []
    telemetry_drop_events = []
    for event in server_events:
        name = event.get("event_name")
        if name == "server_receive_snapshot":
            receive_rows.append({
                **event,
                "stream_type": _normalize_stream(event.get("stream_type")),
                "direction": "receive",
                "packets_received": event.get("packets_received"),
            })
        elif name == "server_forward_snapshot":
            forward_rows.append({
                **event,
                "stream_type": _normalize_stream(event.get("stream_type")),
                "direction": "send",
                "packets_sent": event.get("packets_forwarded"),
            })
        elif name == "server_udp_socket_snapshot":
            socket_rows.append(event)
        elif name == "telemetry_queue_drop":
            telemetry_drop_events.append(event)

    if telemetry_drop_events:
        issues.append(
            f"server telemetry queue reported {len(telemetry_drop_events)} drop events"
        )

    receive_checks = []
    forward_checks = []
    for publisher in publishers.values():
        check = _stream_summary(
            receive_rows,
            direction="receive",
            user_id=publisher["user_id"],
            ssrc=publisher["ssrc"],
            stream_type=publisher["stream_type"],
            minimum_duration=minimum_duration,
        )
        check["stage"] = "server_receive"
        receive_checks.append(check)
        for receiver in clients:
            if receiver["user_id"] == publisher["user_id"]:
                continue
            route_rows = [
                row for row in forward_rows
                if int(row.get("user_id") or 0) == publisher["user_id"]
                and int(row.get("subscriber_id") or 0) == receiver["user_id"]
            ]
            check = _stream_summary(
                route_rows,
                direction="send",
                user_id=receiver["user_id"],
                ssrc=publisher["ssrc"],
                stream_type=publisher["stream_type"],
                minimum_duration=minimum_duration,
            )
            check["stage"] = "server_forward"
            check["publisher_user_id"] = publisher["user_id"]
            check["subscriber_user_id"] = receiver["user_id"]
            check["send_errors_total"] = sum(
                int(row.get("send_errors") or 0) for row in route_rows
                if int(row.get("ssrc") or 0) == publisher["ssrc"]
                and row.get("stream_type") == publisher["stream_type"]
            )
            check["pass"] = bool(check["pass"] and check["send_errors_total"] == 0)
            forward_checks.append(check)

    expected_publishers = int(scenario.get("publishers", 0)) + 2 * int(
        scenario.get("video_publishers", 0))
    expected_routes = expected_publishers * max(0, len(clients) - 1)
    if len(publishers) != expected_publishers:
        issues.append(f"expected {expected_publishers} publisher streams, found {len(publishers)}")
    failed = [check for check in receive_checks + forward_checks if not check["pass"]]
    result = bool(
        not issues
        and len(receive_checks) == expected_publishers
        and len(forward_checks) == expected_routes
        and socket_rows
        and not failed
    )
    return {
        "schema_version": SCHEMA_VERSION,
        "status": "evaluated",
        "pass": result,
        "scenario": scenario.get("name"),
        "minimum_duration_seconds": minimum_duration,
        "minimum_rows": minimum_rows,
        "publisher_streams": len(publishers),
        "expected_publisher_streams": expected_publishers,
        "forward_routes": len(forward_checks),
        "expected_forward_routes": expected_routes,
        "server_socket_windows": len(socket_rows),
        "server_send_errors_total": sum(int(row.get("send_errors") or 0)
                                        for row in socket_rows),
        "server_telemetry_drop_events": len(telemetry_drop_events),
        "issues": issues,
        "failed_checks": len(failed),
        "failures": failed,
        "receive_checks": receive_checks,
        "forward_checks": forward_checks,
        "evidence_scope": (
            "server recvfrom and per-subscriber sendto windows; wall-clock alignment "
            "with remote runners is not assumed"
        ),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_dir", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--merge-summary", action="store_true")
    args = parser.parse_args()
    result = analyze_server_forward(args.run_dir)
    output = args.output or args.run_dir / "server-forward-evidence.json"
    output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n",
                      encoding="utf-8")
    if args.merge_summary:
        summary_path = args.run_dir / "summary.json"
        if summary_path.is_file():
            summary = json.loads(summary_path.read_text(encoding="utf-8-sig"))
            summary["server_forward_evidence"] = result
            if not result.get("pass"):
                summary["result"] = "FAIL"
            summary_path.write_text(
                json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"SERVER_FORWARD_EVIDENCE={'PASS' if result.get('pass') else 'FAIL'}")
    print(output)
    return 0 if result.get("pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())
