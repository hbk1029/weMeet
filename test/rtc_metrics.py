"""Deterministic aggregation for WeMeet RTC JSONL artifacts.

Missing samples stay missing: this module never substitutes zero for an
unobserved metric.  It intentionally uses only the Python standard library so
the offline report can be built on a clean Windows test host.
"""

from __future__ import annotations

import json
import math
from datetime import datetime
from pathlib import Path
from typing import Any, Iterable


def load_jsonl(path: Path) -> list[dict[str, Any]]:
    if not path.is_file():
        return []
    rows: list[dict[str, Any]] = []
    with path.open("r", encoding="utf-8-sig") as handle:
        for number, line in enumerate(handle, 1):
            if not line.strip():
                continue
            try:
                value = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"{path}:{number}: invalid JSON: {exc}") from exc
            if isinstance(value, dict):
                rows.append(value)
    return rows


def nearest_rank(values: Iterable[float], percentile: float) -> float | None:
    samples = sorted(float(value) for value in values)
    if not samples:
        return None
    rank = max(1, math.ceil(percentile * len(samples)))
    return samples[min(rank - 1, len(samples) - 1)]


def distribution(values: Iterable[float]) -> dict[str, Any]:
    samples = [float(value) for value in values]
    if not samples:
        return {"status": "missing", "sample_count": 0, "p50": None,
                "p90": None, "p95": None, "p99": None, "max": None,
                "mean": None}
    return {
        "status": "observed",
        "sample_count": len(samples),
        "p50": nearest_rank(samples, 0.50),
        "p90": nearest_rank(samples, 0.90),
        "p95": nearest_rank(samples, 0.95),
        "p99": nearest_rank(samples, 0.99),
        "max": max(samples),
        "mean": sum(samples) / len(samples),
    }


def _event_time_ms(row: dict[str, Any]) -> float | None:
    value = row.get("elapsed_ms")
    if isinstance(value, (int, float)):
        return float(value)
    value = row.get("monotonic_timestamp_us")
    if isinstance(value, (int, float)):
        return float(value) / 1000.0
    return None


def aggregate_first_frame(events: Iterable[dict[str, Any]]) -> dict[str, Any]:
    by_operation: dict[str, dict[str, dict[str, Any]]] = {}
    for row in events:
        operation_id = row.get("operation_id")
        event = str(row.get("event_name", row.get("event", "")))
        if isinstance(operation_id, str) and operation_id:
            by_operation.setdefault(operation_id, {})[event] = row

    stages = {
        "first_rtp_ms": "first_rtp_received",
        "first_assembled_ms": "first_frame_assembled",
        "first_decode_ms": "first_frame_decoded",
        "first_render_ms": "first_frame_rendered",
    }
    samples: dict[str, list[float]] = {name: [] for name in stages}
    pipeline_stages = {
        "first_rtp_to_assembled_ms": "first_frame_assembled",
        "first_rtp_to_decode_ms": "first_frame_decoded",
        "first_rtp_to_render_ms": "first_frame_rendered",
    }
    pipeline_samples: dict[str, list[float]] = {
        name: [] for name in pipeline_stages
    }
    logical_render_samples: dict[str, list[float]] = {
        "audio": [], "camera": [], "screen": [],
    }
    subscribe_count = 0
    first_rtp_success = 0
    for event_map in by_operation.values():
        begin = event_map.get("subscribe_begin")
        if not begin:
            continue
        begin_time = _event_time_ms(begin)
        subscribe_count += 1
        for metric, stage in stages.items():
            end_time = _event_time_ms(event_map.get(stage, {}))
            if begin_time is not None and end_time is not None and end_time >= begin_time:
                samples[metric].append(end_time - begin_time)
        first_rtp_time = _event_time_ms(event_map.get("first_rtp_received", {}))
        if first_rtp_time is not None:
            first_rtp_success += 1
            for metric, stage in pipeline_stages.items():
                end_time = _event_time_ms(event_map.get(stage, {}))
                if end_time is not None and end_time >= first_rtp_time:
                    pipeline_samples[metric].append(end_time - first_rtp_time)
            render_time = _event_time_ms(event_map.get("first_frame_rendered", {}))
            stream_type = str(begin.get("stream_type", ""))
            logical_type = stream_type.split("_", 1)[0]
            if (logical_type in logical_render_samples and render_time is not None
                    and render_time >= first_rtp_time):
                logical_render_samples[logical_type].append(
                    render_time - first_rtp_time
                )
    return {
        "subscribe_count": subscribe_count,
        "first_rtp_success_count": first_rtp_success,
        "subscribe_first_rtp_success_rate": (
            first_rtp_success / subscribe_count if subscribe_count else None
        ),
        **{name: distribution(values) for name, values in samples.items()},
        **{name: distribution(values) for name, values in pipeline_samples.items()},
        "first_rtp_to_render_by_media": {
            name: distribution(values)
            for name, values in logical_render_samples.items()
        },
    }


QOS_NUMERIC_FIELDS = (
    "send_bitrate_bps", "recv_bitrate_bps", "network_packet_loss_rate",
    "post_recovery_loss_rate", "rtt_ms", "jitter_ms", "encode_fps",
    "assembled_fps", "decode_fps", "render_fps", "audio_fifo_ms",
    "pacer_queue_ms", "downlink_queue_packets", "downlink_queue_bytes",
    "dropped_by_queue", "dropped_by_audio_fifo", "dropped_by_jitter_buffer",
    "dropped_by_decoder", "dropped_by_renderer",
)


def aggregate_qos(rows: Iterable[dict[str, Any]]) -> dict[str, Any]:
    materialized = list(rows)
    fields: dict[str, Any] = {}
    for field in QOS_NUMERIC_FIELDS:
        fields[field] = distribution(
            row[field] for row in materialized
            if isinstance(row.get(field), (int, float))
        )

    streams: dict[str, dict[str, Any]] = {}
    for row in materialized:
        key = f"{row.get('direction', 'unknown')}:{row.get('ssrc', 'missing')}"
        entry = streams.setdefault(key, {
            "ssrc": row.get("ssrc"),
            "direction": row.get("direction"),
            "stream_type": row.get("stream_type"),
            "snapshot_count": 0,
        })
        entry["snapshot_count"] += 1
    return {"snapshot_count": len(materialized), "fields": fields,
            "streams": sorted(streams.values(), key=lambda item: (
                str(item["direction"]), str(item["ssrc"]))) }


def aggregate_stalls(events: Iterable[dict[str, Any]]) -> dict[str, Any]:
    ends = [row for row in events
            if row.get("event_name", row.get("event")) == "stall_end"]
    groups: dict[str, list[float]] = {}
    bad_cases: list[dict[str, Any]] = []
    for row in ends:
        duration = row.get("duration_ms")
        if not isinstance(duration, (int, float)):
            continue
        key = f"{row.get('stream_type', 'unknown')}:{row.get('stall_stage', 'unknown')}"
        groups.setdefault(key, []).append(float(duration))
        bad_cases.append({
            "role": row.get("role"), "ssrc": row.get("ssrc"),
            "stream_type": row.get("stream_type"),
            "stage": row.get("stall_stage"), "duration_ms": float(duration),
            "ended_by_session": bool(row.get("ended_by_session")),
            "timestamp_utc": row.get("timestamp_utc"),
        })
    return {
        "total_count": len(bad_cases),
        "duration_ms": distribution(case["duration_ms"] for case in bad_cases),
        "groups": {key: distribution(values) for key, values in sorted(groups.items())},
        "bad_cases": sorted(bad_cases, key=lambda case: case["duration_ms"], reverse=True),
    }


def aggregate_resources(rows: Iterable[dict[str, Any]]) -> dict[str, Any]:
    materialized = list(rows)
    cpu = distribution(row["cpu_percent"] for row in materialized
                       if isinstance(row.get("cpu_percent"), (int, float)))
    rss_values = [int(row["rss_bytes"]) for row in materialized
                  if isinstance(row.get("rss_bytes"), (int, float))]
    timestamps: list[datetime] = []
    for row in materialized:
        try:
            timestamps.append(datetime.fromisoformat(str(row["timestamp_utc"]).replace("Z", "+00:00")))
        except (KeyError, ValueError):
            pass
    return {
        "sample_count": len(materialized),
        "cpu_percent": cpu,
        "rss_bytes": distribution(rss_values),
        "rss_growth_bytes": rss_values[-1] - rss_values[0] if len(rss_values) >= 2 else None,
        "duration_seconds": ((max(timestamps) - min(timestamps)).total_seconds()
                             if len(timestamps) >= 2 else None),
    }
