#!/usr/bin/env python3
"""Validate and summarize test-only sender/receiver media evidence.

The dump contract is intentionally simple: PCM16LE bytes plus a TSV index for
audio, and concatenated PNG bytes plus a TSV index and per-frame timeline for
video. Missing evidence remains ``missing``; it is never converted to zero.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import wave
from collections import Counter
from pathlib import Path
from typing import Any, Iterable


SCHEMA_VERSION = "rtc-media-dump-summary/v1"
STREAMS = ("audio", "camera", "screen")


def _read_tsv(path: Path) -> list[dict[str, str]]:
    with path.open("r", encoding="utf-8-sig", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t"))


def _integer(row: dict[str, str], field: str, default: int | None = None) -> int:
    value = row.get(field)
    if value in (None, ""):
        if default is None:
            raise ValueError(f"missing {field}")
        return default
    return int(value)


def _nearest_rank(values: Iterable[int], percentile: float) -> int | None:
    ordered = sorted(values)
    if not ordered:
        return None
    rank = max(1, math.ceil(len(ordered) * percentile))
    return ordered[rank - 1]


def _validate_rows(rows: list[dict[str, str]], payload_size: int) -> tuple[list[dict[str, Any]], list[str]]:
    normalized: list[dict[str, Any]] = []
    issues: list[str] = []
    previous_frame_id = -1
    expected_offset = 0
    for ordinal, row in enumerate(rows):
        try:
            frame_id = _integer(row, "frame_id", ordinal)
            capture_ms = _integer(row, "capture_ms")
            arrival_ms = _integer(row, "arrival_ms", capture_ms)
            offset = _integer(row, "offset")
            size = _integer(row, "size")
        except (TypeError, ValueError) as exc:
            issues.append(f"row {ordinal + 2}: {exc}")
            continue
        if frame_id <= previous_frame_id:
            issues.append(f"row {ordinal + 2}: frame_id is not strictly increasing")
        if offset < 0 or size <= 0 or offset + size > payload_size:
            issues.append(f"row {ordinal + 2}: payload range is outside the data file")
        if offset != expected_offset:
            issues.append(
                f"row {ordinal + 2}: payload offset {offset} is not the expected "
                f"contiguous offset {expected_offset}"
            )
        previous_frame_id = frame_id
        expected_offset = offset + size
        item: dict[str, Any] = {
            "frame_id": frame_id,
            "capture_ms": capture_ms,
            "arrival_ms": arrival_ms,
            "offset": offset,
            "size": size,
        }
        for field in ("sample_rate", "channels", "samples", "ssrc", "width", "height"):
            if row.get(field) not in (None, ""):
                item[field] = int(row[field])
        normalized.append(item)
    if expected_offset != payload_size:
        issues.append(
            f"indexed payload ends at {expected_offset}, data file size is {payload_size}"
        )
    return normalized, issues


def _summarize_index(payload_path: Path, index_path: Path) -> dict[str, Any]:
    missing = [str(path) for path in (payload_path, index_path) if not path.is_file()]
    if missing:
        return {"status": "missing", "missing_files": missing}
    payload_size = payload_path.stat().st_size
    try:
        rows, issues = _validate_rows(_read_tsv(index_path), payload_size)
    except (OSError, csv.Error, UnicodeError) as exc:
        return {"status": "invalid", "issues": [str(exc)]}
    captures = [row["capture_ms"] for row in rows]
    arrivals = [row["arrival_ms"] for row in rows]
    intervals = [right - left for left, right in zip(arrivals, arrivals[1:]) if right >= left]
    result: dict[str, Any] = {
        "status": "invalid" if issues else ("complete" if rows else "empty"),
        "frame_count": len(rows),
        "payload_bytes": payload_size,
        "capture_start_ms": min(captures) if captures else None,
        "capture_end_ms": max(captures) if captures else None,
        "arrival_interval_p95_ms": _nearest_rank(intervals, 0.95),
        "max_arrival_gap_ms": max(intervals) if intervals else None,
        "frame_id_start": rows[0]["frame_id"] if rows else None,
        "frame_id_end": rows[-1]["frame_id"] if rows else None,
        "issues": issues,
    }
    dimensions = Counter(
        (row.get("width"), row.get("height"))
        for row in rows
        if row.get("width") and row.get("height")
    )
    if dimensions:
        result["dimensions"] = [
            {"width": width, "height": height, "frames": count}
            for (width, height), count in dimensions.most_common()
        ]
    formats = Counter(
        (row.get("sample_rate"), row.get("channels"))
        for row in rows
        if row.get("sample_rate") and row.get("channels")
    )
    if formats:
        result["audio_formats"] = [
            {"sample_rate": rate, "channels": channels, "frames": count}
            for (rate, channels), count in formats.most_common()
        ]
    ssrcs = sorted({row["ssrc"] for row in rows if row.get("ssrc")})
    if ssrcs:
        result["ssrcs"] = ssrcs
    return result


def summarize_media_dir(directory: Path, prefix: str) -> dict[str, Any]:
    audio = _summarize_index(directory / f"{prefix}_audio.pcm", directory / f"{prefix}_audio.tsv")
    video: dict[str, Any] = {}
    for stream in ("camera", "screen"):
        summary = _summarize_index(
            directory / f"{prefix}_{stream}.bin", directory / f"{prefix}_{stream}.tsv"
        )
        timeline = directory / f"{prefix}_{stream}_frames.tsv"
        if not timeline.is_file():
            summary.setdefault("missing_files", []).append(str(timeline))
            if summary["status"] == "complete":
                summary["status"] = "missing"
        else:
            try:
                timeline_rows = _read_tsv(timeline)
                summary["timeline_frame_count"] = len(timeline_rows)
                frame_ids = [
                    _integer(row, "frame_id", ordinal)
                    for ordinal, row in enumerate(timeline_rows)
                ]
                summary["timeline_frame_id_start"] = frame_ids[0] if frame_ids else None
                summary["timeline_frame_id_end"] = frame_ids[-1] if frame_ids else None
            except (OSError, ValueError, csv.Error, UnicodeError) as exc:
                summary["status"] = "invalid"
                summary.setdefault("issues", []).append(f"timeline: {exc}")
        video[stream] = summary
    return {"audio": audio, **video}


def build_summary(reference_dir: Path, receiver_dir: Path) -> dict[str, Any]:
    reference = summarize_media_dir(reference_dir, "ref")
    receiver = summarize_media_dir(receiver_dir, "deg")
    required_states = [
        reference[stream]["status"] for stream in STREAMS
    ] + [receiver[stream]["status"] for stream in STREAMS]
    if all(state == "complete" for state in required_states):
        status = "complete"
    elif any(state == "invalid" for state in required_states):
        status = "invalid"
    else:
        status = "not_evaluated"
    return {
        "schema_version": SCHEMA_VERSION,
        "status": status,
        "reference_dir": str(reference_dir.resolve()),
        "receiver_dir": str(receiver_dir.resolve()),
        "reference": reference,
        "receiver": receiver,
    }


def write_audio_wav(directory: Path, prefix: str, destination: Path) -> None:
    summary = _summarize_index(directory / f"{prefix}_audio.pcm", directory / f"{prefix}_audio.tsv")
    if summary.get("status") != "complete":
        raise ValueError(f"{prefix}_audio dump is not complete")
    formats = summary.get("audio_formats", [])
    if len(formats) != 1:
        raise ValueError("audio dump must contain exactly one sample format")
    audio_format = formats[0]
    pcm = (directory / f"{prefix}_audio.pcm").read_bytes()
    destination.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(destination), "wb") as output:
        output.setnchannels(audio_format["channels"])
        output.setsampwidth(2)
        output.setframerate(audio_format["sample_rate"])
        output.writeframes(pcm)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-dir", required=True, type=Path)
    parser.add_argument("--receiver-dir", required=True, type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--write-wav", action="store_true")
    args = parser.parse_args()
    summary = build_summary(args.reference_dir, args.receiver_dir)
    output = args.output or args.receiver_dir.parent / "media-dump-summary.json"
    output.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if args.write_wav:
        write_audio_wav(args.reference_dir, "ref", output.with_name("reference-audio.wav"))
        write_audio_wav(args.receiver_dir, "deg", output.with_name("receiver-audio.wav"))
    print(json.dumps({"status": summary["status"], "output": str(output)}, ensure_ascii=False))
    return 0 if summary["status"] == "complete" else 2


if __name__ == "__main__":
    raise SystemExit(main())
