"""Helpers for evaluating WeMeet media-smoke artifacts."""

from __future__ import annotations

import json
import subprocess
from datetime import datetime, timedelta
from pathlib import Path
from typing import Any, Iterable


RTC_EVENT_CONTEXT_FIELDS = {
    "schema_version",
    "test_run_id",
    "session_id",
    "operation_id",
    "room_id",
    "user_id",
    "ssrc",
    "stream_type",
    "direction",
    "event_name",
    "monotonic_timestamp_us",
    "wall_timestamp_ms",
    "result",
    "error_code",
    "role",
    "process_id",
    "app_version",
    "git_commit",
    "protocol_version",
}

RTC_OPERATION_TERMINALS = {
    "login_begin": {"login_success", "login_failed"},
    "join_begin": {"join_success", "join_failed"},
    "publish_begin": {"first_rtp_sent", "publish_failed"},
    "subscribe_begin": {"first_rtp_received", "subscribe_failed"},
    "reconnect_begin": {"reconnect_success", "reconnect_failed"},
    "leave_begin": {"leave_end", "leave_failed"},
}
RTC_TERMINAL_EVENTS = {
    event for terminals in RTC_OPERATION_TERMINALS.values() for event in terminals
}


def load_json(path: Path) -> dict[str, Any]:
    # Windows PowerShell 5.1 writes a UTF-8 BOM for Set-Content -Encoding UTF8.
    with path.open("r", encoding="utf-8-sig") as handle:
        return json.load(handle)


def load_jsonl(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    with path.open("r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError as exc:
                raise ValueError(f"{path}:{line_number}: invalid JSON: {exc}") from exc
    return rows


def validate_event_context(
    rows: Iterable[dict[str, Any]], expected_run_id: str, expected_role: str
) -> list[dict[str, Any]]:
    issues: list[dict[str, Any]] = []
    session_ids: set[str] = set()
    for index, row in enumerate(rows, 1):
        missing = sorted(RTC_EVENT_CONTEXT_FIELDS - row.keys())
        if missing:
            issues.append({"line": index, "issue": "missing_fields", "fields": missing})
            continue
        if row.get("schema_version") != "rtc-test/v1":
            issues.append({"line": index, "issue": "schema_version", "value": row.get("schema_version")})
        if row.get("test_run_id") != expected_run_id:
            issues.append({"line": index, "issue": "test_run_id", "value": row.get("test_run_id")})
        if row.get("role") != expected_role:
            issues.append({"line": index, "issue": "role", "value": row.get("role")})
        if row.get("event_name") != row.get("event"):
            issues.append({"line": index, "issue": "event_alias_mismatch"})
        session_id = row.get("session_id")
        if not isinstance(session_id, str) or not session_id:
            issues.append({"line": index, "issue": "invalid_session_id"})
        else:
            session_ids.add(session_id)
        for field in ("monotonic_timestamp_us", "wall_timestamp_ms", "process_id"):
            if not isinstance(row.get(field), (int, float)):
                issues.append({"line": index, "issue": f"invalid_{field}"})
    if len(session_ids) > 1:
        issues.append({"issue": "multiple_session_ids", "values": sorted(session_ids)})
    return issues


def validate_operation_lifecycles(rows: Iterable[dict[str, Any]]) -> list[dict[str, Any]]:
    materialized = list(rows)
    by_operation: dict[str, list[str]] = {}
    issues: list[dict[str, Any]] = []
    for index, row in enumerate(materialized, 1):
        event = str(row.get("event_name", row.get("event", "")))
        operation_id = row.get("operation_id")
        if event in RTC_OPERATION_TERMINALS and not operation_id:
            issues.append({"line": index, "issue": "begin_without_operation_id", "event": event})
        if event in RTC_TERMINAL_EVENTS and not operation_id:
            issues.append({"line": index, "issue": "terminal_without_operation_id", "event": event})
        if isinstance(operation_id, str) and operation_id:
            by_operation.setdefault(operation_id, []).append(event)

    for operation_id, events in by_operation.items():
        begins = [event for event in events if event in RTC_OPERATION_TERMINALS]
        terminal_events = [event for event in events if event in RTC_TERMINAL_EVENTS]
        if len(begins) > 1:
            issues.append({"operation_id": operation_id, "issue": "multiple_begins", "events": events})
        if terminal_events and not begins:
            issues.append(
                {
                    "operation_id": operation_id,
                    "issue": "terminal_without_begin",
                    "terminals": terminal_events,
                }
            )
        for begin in begins:
            terminals = RTC_OPERATION_TERMINALS[begin]
            matches = [event for event in events if event in terminals]
            if len(matches) != 1:
                issues.append(
                    {
                        "operation_id": operation_id,
                        "issue": "terminal_count",
                        "begin": begin,
                        "terminals": matches,
                    }
                )
    return issues


def parse_time(value: str) -> datetime:
    return datetime.fromisoformat(value.replace("Z", "+00:00"))


def nested_number(row: dict[str, Any], path: str) -> float:
    value: Any = row
    for part in path.split("."):
        value = value[part]
    return float(value)


def longest_nonzero_run(rows: Iterable[dict[str, Any]], metric: str) -> int:
    longest = 0
    current = 0
    previous: datetime | None = None
    for row in sorted(rows, key=lambda item: item.get("timestamp_utc", "")):
        timestamp = parse_time(str(row["timestamp_utc"]))
        nonzero = nested_number(row, metric) > 0
        adjacent = previous is None or (timestamp - previous).total_seconds() <= 2.2
        current = current + 1 if nonzero and adjacent else (1 if nonzero else 0)
        longest = max(longest, current)
        previous = timestamp
    return longest


def first_nonzero_after(
    rows: Iterable[dict[str, Any]], metric: str, timestamp: datetime
) -> float | None:
    delays = []
    for row in rows:
        row_time = parse_time(str(row["timestamp_utc"]))
        if row_time >= timestamp and nested_number(row, metric) > 0:
            delays.append((row_time - timestamp).total_seconds())
    return min(delays) if delays else None


def metric_window_summary(
    rows: Iterable[dict[str, Any]],
    metric: str,
    start: datetime,
    end: datetime,
    grace_seconds: float = 0.0,
) -> dict[str, int]:
    """Count zero/non-zero samples in a bounded metric window after propagation grace."""
    effective_start = start + timedelta(seconds=grace_seconds)
    values = [
        nested_number(row, metric)
        for row in rows
        if effective_start <= parse_time(str(row["timestamp_utc"])) < end
    ]
    zero = sum(value == 0 for value in values)
    return {
        "sample_count": len(values),
        "zero_count": zero,
        "nonzero_count": len(values) - zero,
    }


def probe_recording(ffprobe: Path, recording: Path) -> dict[str, Any]:
    command = [
        str(ffprobe),
        "-v",
        "error",
        "-show_entries",
        "format=duration,size:stream=codec_name,codec_type",
        "-of",
        "json",
        str(recording),
    ]
    completed = subprocess.run(command, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr.strip() or "ffprobe failed")
    return json.loads(completed.stdout)
