#!/usr/bin/env python3
"""Measure receiver-side A/V presentation alignment from standard media cues.

The result deliberately separates a same-receiver presentation measurement
from cross-machine end-to-end delay.  ``arrival_ms`` for ``play_audio`` and
``present_screen`` is produced by one StatsCollector clock, so their
difference is valid without synchronizing the sender and receiver clocks.
Absolute E2E delay remains ``not_evaluated`` until an RTCP/NTP or equivalent
cross-machine mapping is proven.
"""

from __future__ import annotations

import argparse
import csv
import io
import json
import math
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image


SCHEMA_VERSION = "rtc-av-sync/v1"
CUE_PERIOD_MS = 2000
CUE_DURATION_MS = 160


def _nearest_rank(values: list[float], percentile: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    rank = max(1, math.ceil(percentile * len(ordered)))
    return float(ordered[rank - 1])


def _read_audio(directory: Path) -> list[dict[str, Any]]:
    pcm_path = directory / "play_audio.pcm"
    index_path = directory / "play_audio.tsv"
    if not pcm_path.is_file() or not index_path.is_file():
        return []
    raw = pcm_path.read_bytes()
    rows: list[dict[str, Any]] = []
    with index_path.open("r", encoding="utf-8-sig", newline="") as handle:
        for row in csv.DictReader(handle, delimiter="\t"):
            try:
                offset, size = int(row["offset"]), int(row["size"])
                if offset < 0 or size <= 0 or size % 2 or offset + size > len(raw):
                    continue
                rows.append({
                    "capture_ms": int(row["capture_ms"]),
                    "arrival_ms": int(row["arrival_ms"]),
                    "sample_rate": int(row.get("sample_rate") or 48000),
                    "samples": np.frombuffer(raw[offset : offset + size], dtype="<i2").copy(),
                })
            except (KeyError, TypeError, ValueError):
                continue
    return rows


def _tone_ratio(samples: np.ndarray, sample_rate: int) -> float:
    if samples.size < 64:
        return 0.0
    signal = samples.astype(np.float64)
    signal -= signal.mean()
    spectrum = np.abs(np.fft.rfft(signal * np.hanning(signal.size))) ** 2
    frequencies = np.fft.rfftfreq(signal.size, 1.0 / sample_rate)
    cue = float(spectrum[(frequencies >= 900) & (frequencies <= 1100)].sum())
    base = float(spectrum[(frequencies >= 350) & (frequencies <= 550)].sum())
    return cue / max(base, 1e-12)


def _audio_cues(directory: Path, minimum_ratio: float) -> dict[int, dict[str, Any]]:
    cues: dict[int, dict[str, Any]] = {}
    for row in _read_audio(directory):
        capture_ms = int(row["capture_ms"])
        if capture_ms % CUE_PERIOD_MS >= CUE_DURATION_MS:
            continue
        ratio = _tone_ratio(row["samples"], int(row["sample_rate"]))
        if ratio < minimum_ratio:
            continue
        period = capture_ms // CUE_PERIOD_MS
        current = cues.get(period)
        if current is None or capture_ms < current["capture_ms"]:
            cues[period] = {**row, "tone_ratio": ratio}
    return cues


def _read_video(directory: Path) -> list[dict[str, Any]]:
    payload_path = directory / "present_screen.bin"
    index_path = directory / "present_screen.tsv"
    if not payload_path.is_file() or not index_path.is_file():
        return []
    payload = payload_path.read_bytes()
    rows: list[dict[str, Any]] = []
    with index_path.open("r", encoding="utf-8-sig", newline="") as handle:
        for row in csv.DictReader(handle, delimiter="\t"):
            try:
                offset, size = int(row["offset"]), int(row["size"])
                if offset < 0 or size <= 0 or offset + size > len(payload):
                    continue
                pixels = np.asarray(
                    Image.open(io.BytesIO(payload[offset : offset + size])).convert("RGB"),
                    dtype=np.uint8,
                )
                rows.append({
                    "capture_ms": int(row["capture_ms"]),
                    "arrival_ms": int(row["arrival_ms"]),
                    "pixels": pixels,
                })
            except (KeyError, TypeError, ValueError, OSError):
                continue
    return rows


def _checker_contrast(pixels: np.ndarray) -> float:
    height, width = pixels.shape[:2]
    # Synthetic source cue rectangle: x=[w-136,w-24), y=[88,200) at 1280x720.
    x0, x1 = round(width * 1144 / 1280), round(width * 1256 / 1280)
    y0, y1 = round(height * 88 / 720), round(height * 200 / 720)
    patch = pixels[max(0, y0):min(height, y1), max(0, x0):min(width, x1)]
    if patch.shape[0] < 12 or patch.shape[1] < 12:
        return 0.0
    luma = (0.299 * patch[:, :, 0] + 0.587 * patch[:, :, 1]
            + 0.114 * patch[:, :, 2])
    margin_y = max(2, round(luma.shape[0] * 16 / 112))
    margin_x = max(2, round(luma.shape[1] * 16 / 112))
    inner = luma[margin_y:-margin_y, margin_x:-margin_x]
    ring_mask = np.ones(luma.shape, dtype=bool)
    ring_mask[margin_y:-margin_y, margin_x:-margin_x] = False
    return float(inner.mean() - luma[ring_mask].mean())


def _video_cues(directory: Path, minimum_contrast: float) -> dict[int, dict[str, Any]]:
    cues: dict[int, dict[str, Any]] = {}
    for row in _read_video(directory):
        capture_ms = int(row["capture_ms"])
        if capture_ms % CUE_PERIOD_MS >= CUE_DURATION_MS:
            continue
        contrast = _checker_contrast(row["pixels"])
        if contrast < minimum_contrast:
            continue
        period = capture_ms // CUE_PERIOD_MS
        current = cues.get(period)
        if current is None or capture_ms < current["capture_ms"]:
            cues[period] = {**row, "checker_contrast": contrast}
    return cues


def analyze_av_sync(
    receiver_dir: Path,
    *,
    minimum_cues: int = 5,
    lower_bound_ms: float = -125.0,
    upper_bound_ms: float = 45.0,
    minimum_tone_ratio: float = 0.08,
    minimum_checker_contrast: float = 80.0,
) -> dict[str, Any]:
    audio = _audio_cues(receiver_dir, minimum_tone_ratio)
    video = _video_cues(receiver_dir, minimum_checker_contrast)
    common_periods = sorted(set(audio) & set(video))
    samples = []
    for period in common_periods:
        audio_row, video_row = audio[period], video[period]
        # The first detected audio and video cue frames are produced by
        # independent 20 ms / 40 ms timers, so their capture timestamps are
        # close but not necessarily identical.  Comparing presentation clocks
        # directly would turn that source scheduling skew into a false A/V
        # offset.  Both capture timestamps share the sender session clock and
        # both presentation timestamps share the receiver StatsCollector
        # clock, therefore the clock origins cancel in the difference of the
        # two end-to-end delays even without cross-machine clock sync.
        capture_skew = float(video_row["capture_ms"] - audio_row["capture_ms"])
        presentation_skew = float(video_row["arrival_ms"] - audio_row["arrival_ms"])
        offset = presentation_skew - capture_skew
        samples.append({
            "cue_period": period,
            "audio_capture_ms": audio_row["capture_ms"],
            "video_capture_ms": video_row["capture_ms"],
            "audio_presentation_ms": audio_row["arrival_ms"],
            "video_presentation_ms": video_row["arrival_ms"],
            "capture_skew_ms": capture_skew,
            "presentation_skew_ms": presentation_skew,
            "av_sync_offset_ms": offset,
            "tone_ratio": audio_row["tone_ratio"],
            "checker_contrast": video_row["checker_contrast"],
        })
    offsets = [row["av_sync_offset_ms"] for row in samples]
    if not audio or not video:
        status = "missing"
        reason = "receiver presentation evidence is missing"
    elif len(samples) < minimum_cues:
        status = "not_evaluated"
        reason = f"need at least {minimum_cues} matched cues"
    else:
        status = "evaluated"
        reason = None
    passed = bool(
        status == "evaluated"
        and min(offsets) >= lower_bound_ms
        and max(offsets) <= upper_bound_ms
    )
    return {
        "schema_version": SCHEMA_VERSION,
        "status": status,
        "pass": passed if status == "evaluated" else None,
        "reason": reason,
        "measurement": "same_sender_capture_skew_vs_same_receiver_presentation_skew",
        "sign_convention": "positive means video is presented later than audio",
        "threshold": {"minimum_ms": lower_bound_ms, "maximum_ms": upper_bound_ms,
                      "minimum_cues": minimum_cues},
        "audio_cue_count": len(audio),
        "video_cue_count": len(video),
        "matched_cue_count": len(samples),
        "av_sync_offset_ms": {
            "p50": _nearest_rank(offsets, 0.50),
            "p95": _nearest_rank(offsets, 0.95),
            "min": min(offsets) if offsets else None,
            "max": max(offsets) if offsets else None,
        },
        "samples": samples,
        "cross_machine_e2e_delay": {
            "status": "not_evaluated",
            "value_ms": None,
            "reason": "no proven sender/receiver wall-clock or RTCP-NTP mapping",
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receiver_dir", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--minimum-cues", type=int, default=5)
    parser.add_argument("--lower-bound-ms", type=float, default=-125.0)
    parser.add_argument("--upper-bound-ms", type=float, default=45.0)
    args = parser.parse_args()
    result = analyze_av_sync(
        args.receiver_dir,
        minimum_cues=args.minimum_cues,
        lower_bound_ms=args.lower_bound_ms,
        upper_bound_ms=args.upper_bound_ms,
    )
    payload = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(payload, encoding="utf-8")
    print(payload, end="")
    if result.get("status") != "evaluated":
        return 2
    return 0 if result.get("pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())
