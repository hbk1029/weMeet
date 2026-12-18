#!/usr/bin/env python3
"""Basic PCM quality metrics for RTC-T5; optional perceptual tools are separate."""

from __future__ import annotations

import argparse
import csv
import json
import math
from pathlib import Path
from typing import Any

import numpy as np


def _load_frames(directory: Path, prefix: str) -> list[dict[str, Any]]:
    pcm_path = directory / f"{prefix}_audio.pcm"
    index_path = directory / f"{prefix}_audio.tsv"
    if not pcm_path.is_file() or not index_path.is_file():
        return []
    raw = pcm_path.read_bytes()
    frames: list[dict[str, Any]] = []
    with index_path.open("r", encoding="utf-8-sig", newline="") as handle:
        for ordinal, row in enumerate(csv.DictReader(handle, delimiter="\t")):
            try:
                offset = int(row["offset"])
                size = int(row["size"])
                if offset < 0 or size <= 0 or offset + size > len(raw) or size % 2:
                    continue
                frames.append(
                    {
                        "frame_id": int(row.get("frame_id") or ordinal),
                        "capture_ms": int(row["capture_ms"]),
                        "arrival_ms": int(row.get("arrival_ms") or row["capture_ms"]),
                        "samples": np.frombuffer(raw[offset : offset + size], dtype="<i2").copy(),
                    }
                )
            except (KeyError, TypeError, ValueError):
                continue
    return sorted(frames, key=lambda frame: (frame["capture_ms"], frame["frame_id"]))


def _pair_frames(
    reference: list[dict[str, Any]], receiver: list[dict[str, Any]]
) -> list[tuple[dict[str, Any], dict[str, Any]]]:
    by_capture: dict[int, list[dict[str, Any]]] = {}
    for frame in receiver:
        by_capture.setdefault(frame["capture_ms"], []).append(frame)
    pairs = []
    for frame in reference:
        candidates = by_capture.get(frame["capture_ms"])
        if candidates:
            pairs.append((frame, candidates.pop(0)))
    return pairs


def _aligned(reference: np.ndarray, receiver: np.ndarray, max_lag: int) -> tuple[np.ndarray, np.ndarray, int]:
    size = min(reference.size, receiver.size)
    if size == 0:
        return reference[:0], receiver[:0], 0
    # Limit correlation input to six seconds. FFT correlation makes the lag
    # search deterministic without adding scipy as a hard dependency.
    size = min(size, 6 * 48_000)
    ref = reference[:size].astype(np.float64)
    deg = receiver[:size].astype(np.float64)
    fft_size = 1 << (2 * size - 1).bit_length()
    correlation = np.fft.irfft(
        np.fft.rfft(deg, fft_size) * np.conj(np.fft.rfft(ref, fft_size)), fft_size
    )
    lags = range(-max_lag, max_lag + 1)
    lag = max(lags, key=lambda value: correlation[value if value >= 0 else fft_size + value])
    full_ref = reference.astype(np.float64)
    full_deg = receiver.astype(np.float64)
    if lag >= 0:
        aligned_size = min(full_ref.size, full_deg.size - lag)
        return full_ref[:aligned_size], full_deg[lag : lag + aligned_size], lag
    aligned_size = min(full_ref.size + lag, full_deg.size)
    return full_ref[-lag : -lag + aligned_size], full_deg[:aligned_size], lag


def _rms(samples: np.ndarray) -> float | None:
    if not samples.size:
        return None
    return float(np.sqrt(np.mean(np.square(samples.astype(np.float64)))))


def analyze_audio(
    reference_dir: Path,
    receiver_dir: Path,
    *,
    sample_rate: int = 48_000,
    max_alignment_ms: int = 120,
) -> dict[str, Any]:
    reference_frames = _load_frames(reference_dir, "ref")
    receiver_frames = _load_frames(receiver_dir, "deg")
    if not reference_frames or not receiver_frames:
        return {
            "status": "missing",
            "reference_frames": len(reference_frames) or None,
            "receiver_frames": len(receiver_frames) or None,
        }
    pairs = _pair_frames(reference_frames, receiver_frames)
    if not pairs:
        return {
            "status": "not_evaluated",
            "reason": "no capture_ms-aligned PCM frames",
            "reference_frames": len(reference_frames),
            "receiver_frames": len(receiver_frames),
        }
    reference = np.concatenate([pair[0]["samples"] for pair in pairs])
    receiver = np.concatenate([pair[1]["samples"] for pair in pairs])
    aligned_ref, aligned_deg, lag = _aligned(
        reference, receiver, sample_rate * max_alignment_ms // 1000
    )
    reference_power = float(np.dot(aligned_ref, aligned_ref))
    gain = float(np.dot(aligned_ref, aligned_deg) / reference_power) if reference_power > 0 else None
    if gain is None:
        snr_db = None
    else:
        signal = gain * aligned_ref
        noise = aligned_deg - signal
        signal_power = float(np.mean(signal * signal)) if signal.size else 0.0
        noise_power = float(np.mean(noise * noise)) if noise.size else 0.0
        snr_db = (
            None
            if signal_power <= 0
            else (100.0 if noise_power <= 1e-12 else 10.0 * math.log10(signal_power / noise_power))
        )
    receiver_rms_by_frame = np.array([_rms(pair[1]["samples"]) or 0.0 for pair in pairs])
    receiver_float = receiver.astype(np.float64)
    clipping_ratio = float(np.mean(np.abs(receiver_float) >= 32760.0)) if receiver.size else None
    silence_frame_ratio = float(np.mean(receiver_rms_by_frame < 100.0)) if pairs else None
    arrival_gaps: list[int] = []
    active_arrival_duration_ms = 0
    for previous, current in zip(receiver_frames, receiver_frames[1:]):
        capture_gap = current["capture_ms"] - previous["capture_ms"]
        arrival_gap = current["arrival_ms"] - previous["arrival_ms"]
        if 0 <= capture_gap <= 80 and arrival_gap >= 0:
            active_arrival_duration_ms += arrival_gap
            if arrival_gap > 80:
                arrival_gaps.append(arrival_gap)
    stall_duration_ms = sum(gap - 20 for gap in arrival_gaps)
    stall_ratio = (
        stall_duration_ms / active_arrival_duration_ms
        if active_arrival_duration_ms > 0
        else None
    )
    result = {
        "status": "evaluated",
        "reference_frames": len(reference_frames),
        "receiver_frames": len(receiver_frames),
        "paired_frames": len(pairs),
        "aligned_samples": int(aligned_ref.size),
        "alignment_lag_samples": lag,
        "alignment_lag_ms": lag * 1000.0 / sample_rate,
        "reference_rms": _rms(reference),
        "receiver_rms": _rms(receiver),
        "receiver_peak_abs": int(np.max(np.abs(receiver.astype(np.int32)))) if receiver.size else None,
        "clipping_ratio": clipping_ratio,
        "silence_frame_ratio": silence_frame_ratio,
        "gain_compensated_snr_db": snr_db,
        "stall_count_80ms": len(arrival_gaps),
        "stall_duration_ms": stall_duration_ms,
        "stall_ratio": stall_ratio,
        "max_arrival_gap_ms": max(arrival_gaps) if arrival_gaps else None,
    }
    result["pass"] = bool(
        len(pairs) >= 100
        and clipping_ratio is not None
        and clipping_ratio <= 0.01
        and silence_frame_ratio is not None
        and silence_frame_ratio <= 0.10
        and snr_db is not None
        and snr_db >= 10.0
        and stall_ratio is not None
        and stall_ratio < 0.005
        and abs(result["alignment_lag_ms"]) <= max_alignment_ms
    )
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference_dir", type=Path)
    parser.add_argument("receiver_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = analyze_audio(args.reference_dir, args.receiver_dir)
    payload = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(payload, encoding="utf-8")
    print(payload, end="")
    if result.get("status") != "evaluated":
        return 2
    return 0 if result.get("pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())
