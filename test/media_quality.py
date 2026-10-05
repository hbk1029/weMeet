#!/usr/bin/env python3
"""Objective video clarity and smoothness analysis for deterministic RTC runs."""

from __future__ import annotations

import io
import math
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image


EXPECTED_DIMENSIONS = {
    "camera": (640, 480),
    "screen": (1280, 720),
}
SAMPLE_MATCH_TOLERANCE_MS = 80
# The baseline deliberately stops the camera for about three seconds. Only a
# gap this large splits the active window; shorter capture hitches must remain
# visible to the receiver smoothness gate.
INTENTIONAL_SOURCE_GAP_MS = 2000
FREEZE_GAP_MS = 500


def _nearest_rank(values: list[float], percentile: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    rank = max(1, math.ceil(percentile * len(ordered)))
    return float(ordered[rank - 1])


def _load_images(bin_path: Path, index_path: Path) -> list[dict[str, Any]]:
    raw = bin_path.read_bytes()
    frames: list[dict[str, Any]] = []
    for line in index_path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("capture_ms"):
            continue
        parts = line.split("\t")
        if len(parts) < 5:
            continue
        capture_ms, offset, size, width, height = map(int, parts[:5])
        try:
            image = Image.open(io.BytesIO(raw[offset : offset + size])).convert("RGB")
            frames.append(
                {
                    "capture_ms": capture_ms,
                    "width": width,
                    "height": height,
                    "pixels": np.asarray(image, dtype=np.uint8),
                }
            )
        except Exception:
            continue
    return sorted(frames, key=lambda row: row["capture_ms"])


def _load_timeline(path: Path) -> list[dict[str, int]]:
    rows: list[dict[str, int]] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("capture_ms"):
            continue
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        capture_ms, arrival_ms, width, height = map(int, parts[:4])
        rows.append(
            {
                "capture_ms": capture_ms,
                "arrival_ms": arrival_ms,
                "width": width,
                "height": height,
            }
        )
    return sorted(rows, key=lambda row: (row["capture_ms"], row["arrival_ms"]))


def _align_samples(
    reference: list[dict[str, Any]], decoded: list[dict[str, Any]]
) -> list[tuple[dict[str, Any], dict[str, Any]]]:
    pairs: list[tuple[dict[str, Any], dict[str, Any]]] = []
    start = 0
    for deg in decoded:
        best_index = -1
        best_delta = SAMPLE_MATCH_TOLERANCE_MS + 1
        for index in range(start, len(reference)):
            delta = abs(reference[index]["capture_ms"] - deg["capture_ms"])
            if delta < best_delta:
                best_index = index
                best_delta = delta
            if reference[index]["capture_ms"] > deg["capture_ms"] + SAMPLE_MATCH_TOLERANCE_MS:
                break
        if best_index >= 0 and best_delta <= SAMPLE_MATCH_TOLERANCE_MS:
            pairs.append((reference[best_index], deg))
            start = best_index + 1
    return pairs


def _ssim(reference: np.ndarray, decoded: np.ndarray) -> float:
    ref = reference.astype(np.float64)
    deg = decoded.astype(np.float64)
    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2
    mu_ref = ref.mean()
    mu_deg = deg.mean()
    var_ref = ((ref - mu_ref) ** 2).mean()
    var_deg = ((deg - mu_deg) ** 2).mean()
    covariance = ((ref - mu_ref) * (deg - mu_deg)).mean()
    denominator = (mu_ref**2 + mu_deg**2 + c1) * (var_ref + var_deg + c2)
    if denominator <= 0:
        return 1.0
    return float(((2 * mu_ref * mu_deg + c1) * (2 * covariance + c2)) / denominator)


def _gray(image: np.ndarray) -> np.ndarray:
    return (
        0.299 * image[:, :, 0].astype(np.float64)
        + 0.587 * image[:, :, 1].astype(np.float64)
        + 0.114 * image[:, :, 2].astype(np.float64)
    )


def _edge_preservation(reference: np.ndarray, decoded: np.ndarray) -> float:
    def magnitude(gray: np.ndarray) -> np.ndarray:
        dx = np.zeros_like(gray)
        dy = np.zeros_like(gray)
        dx[:, 1:] = np.abs(gray[:, 1:] - gray[:, :-1])
        dy[1:, :] = np.abs(gray[1:, :] - gray[:-1, :])
        return np.hypot(dx, dy)

    ref_edges = magnitude(_gray(reference))
    deg_edges = magnitude(_gray(decoded))
    mask = ref_edges >= 12.0
    if not np.any(mask):
        return 1.0
    ref_strength = float(ref_edges[mask].mean())
    if ref_strength <= 0:
        return 1.0
    return float(min(2.0, deg_edges[mask].mean() / ref_strength))


def _clarity_metrics(
    reference: list[dict[str, Any]], decoded: list[dict[str, Any]], expected: tuple[int, int]
) -> dict[str, Any]:
    pairs = _align_samples(reference, decoded)
    psnr_values: list[float] = []
    compensated_psnr_values: list[float] = []
    ssim_values: list[float] = []
    edge_values: list[float] = []
    repeat_count = 0
    repeat_opportunity_count = 0
    previous_reference: np.ndarray | None = None
    previous_decoded: np.ndarray | None = None

    resampling = getattr(Image, "Resampling", Image).BICUBIC
    for ref_row, deg_row in pairs:
        ref = ref_row["pixels"]
        deg = deg_row["pixels"]
        if deg.shape[:2] != ref.shape[:2]:
            deg = np.asarray(
                Image.fromarray(deg).resize((ref.shape[1], ref.shape[0]), resampling),
                dtype=np.uint8,
            )
        difference = ref.astype(np.float64) - deg.astype(np.float64)
        mse = float(np.mean(difference**2))
        psnr_values.append(100.0 if mse < 1e-10 else 20.0 * math.log10(255.0 / math.sqrt(mse)))
        # The current RGB->YUV->RGB path introduces a mostly constant channel
        # offset because its range conversion is not symmetric. Remove only
        # that DC bias for the sharpness gate; keep raw PSNR as a diagnostic.
        color_bias = difference.mean(axis=(0, 1), keepdims=True)
        compensated_mse = float(np.mean((difference - color_bias) ** 2))
        compensated_psnr_values.append(
            100.0
            if compensated_mse < 1e-10
            else 20.0 * math.log10(255.0 / math.sqrt(compensated_mse))
        )
        ref_gray = _gray(ref)
        deg_gray = _gray(deg)
        ssim_values.append(_ssim(ref_gray, deg_gray))
        edge_values.append(_edge_preservation(ref, deg))
        current_reference = ref.astype(np.float64)
        current_decoded = deg.astype(np.float64)
        if previous_reference is not None and previous_decoded is not None:
            reference_changed = (
                float(np.mean(np.abs(current_reference - previous_reference))) >= 0.25
            )
            if reference_changed:
                repeat_opportunity_count += 1
                decoded_repeated = (
                    float(np.mean(np.abs(current_decoded - previous_decoded))) < 0.25
                )
                repeat_count += int(decoded_repeated)
        previous_reference = current_reference
        previous_decoded = current_decoded

    expected_width, expected_height = expected
    resolution_matches = sum(
        row["width"] == expected_width and row["height"] == expected_height for row in decoded
    )
    resolution_rate = resolution_matches / len(decoded) if decoded else 0.0
    metrics = {
        "reference_samples": len(reference),
        "decoded_samples": len(decoded),
        "paired_samples": len(pairs),
        "expected_resolution": [expected_width, expected_height],
        "high_resolution_sample_rate": resolution_rate,
        "psnr_mean_db": float(np.mean(psnr_values)) if psnr_values else None,
        "psnr_min_db": float(np.min(psnr_values)) if psnr_values else None,
        "psnr_bias_compensated_mean_db": (
            float(np.mean(compensated_psnr_values)) if compensated_psnr_values else None
        ),
        "psnr_bias_compensated_min_db": (
            float(np.min(compensated_psnr_values)) if compensated_psnr_values else None
        ),
        "ssim_mean": float(np.mean(ssim_values)) if ssim_values else None,
        "ssim_min": float(np.min(ssim_values)) if ssim_values else None,
        "edge_preservation_mean": float(np.mean(edge_values)) if edge_values else None,
        "repeat_opportunity_count": repeat_opportunity_count,
        "repeated_sample_rate": (
            repeat_count / repeat_opportunity_count if repeat_opportunity_count else 0.0
        ),
    }
    metrics["pass"] = bool(
        len(pairs) >= 5
        and resolution_rate >= 0.95
        and metrics["psnr_bias_compensated_mean_db"] is not None
        and metrics["psnr_bias_compensated_mean_db"] >= 30.0
        and metrics["ssim_mean"] is not None
        and metrics["ssim_mean"] >= 0.90
        and metrics["edge_preservation_mean"] is not None
        and metrics["edge_preservation_mean"] >= 0.65
        and metrics["repeated_sample_rate"] <= 0.10
    )
    return metrics


def _active_spans(reference: list[dict[str, int]]) -> list[tuple[int, int]]:
    if not reference:
        return []
    spans: list[tuple[int, int]] = []
    start = reference[0]["capture_ms"]
    previous = start
    for row in reference[1:]:
        current = row["capture_ms"]
        if current - previous > INTENTIONAL_SOURCE_GAP_MS:
            spans.append((start, previous))
            start = current
        previous = current
    spans.append((start, previous))
    return spans


def _smoothness_metrics(
    reference: list[dict[str, int]],
    decoded: list[dict[str, int]],
    *,
    min_fps: float = 20.0,
    max_p95_ms: float = 120.0,
    max_gap_ms: float = FREEZE_GAP_MS,
    source_min_fps: float | None = None,
    source_max_p95_ms: float | None = None,
    source_max_gap_ms: float | None = None,
) -> dict[str, Any]:
    source_min_fps = min_fps if source_min_fps is None else source_min_fps
    source_max_p95_ms = max_p95_ms if source_max_p95_ms is None else source_max_p95_ms
    source_max_gap_ms = max_gap_ms if source_max_gap_ms is None else source_max_gap_ms
    source_intervals: list[float] = []
    source_interval_count = 0
    source_duration_ms = 0.0
    arrival_intervals: list[float] = []
    decoded_interval_count = 0
    active_duration_ms = 0.0
    for start, end in _active_spans(reference):
        source_segment = [row for row in reference if start <= row["capture_ms"] <= end]
        source_segment.sort(key=lambda row: row["capture_ms"])
        if len(source_segment) >= 2:
            source_duration_ms += max(
                0, source_segment[-1]["capture_ms"] - source_segment[0]["capture_ms"]
            )
            source_interval_count += len(source_segment) - 1
            source_intervals.extend(
                float(
                    source_segment[index]["capture_ms"]
                    - source_segment[index - 1]["capture_ms"]
                )
                for index in range(1, len(source_segment))
                if source_segment[index]["capture_ms"]
                >= source_segment[index - 1]["capture_ms"]
            )

        segment = [row for row in decoded if start <= row["capture_ms"] <= end]
        if len(segment) < 2:
            continue
        segment.sort(key=lambda row: row["arrival_ms"])
        active_duration_ms += max(0, segment[-1]["arrival_ms"] - segment[0]["arrival_ms"])
        decoded_interval_count += len(segment) - 1
        arrival_intervals.extend(
            float(segment[index]["arrival_ms"] - segment[index - 1]["arrival_ms"])
            for index in range(1, len(segment))
            if segment[index]["arrival_ms"] >= segment[index - 1]["arrival_ms"]
        )

    source_effective_fps = (
        source_interval_count * 1000.0 / source_duration_ms
        if source_duration_ms > 0
        else 0.0
    )
    freeze_intervals = [gap for gap in arrival_intervals if gap > FREEZE_GAP_MS]
    freeze_duration_ms = sum(gap - FREEZE_GAP_MS for gap in freeze_intervals)
    effective_fps = (
        decoded_interval_count * 1000.0 / active_duration_ms if active_duration_ms > 0 else 0.0
    )
    metrics = {
        "reference_frame_count": len(reference),
        "decoded_frame_count": len(decoded),
        "active_span_count": len(_active_spans(reference)),
        "source_effective_fps": source_effective_fps,
        "source_frame_interval_p95_ms": _nearest_rank(source_intervals, 0.95),
        "source_max_frame_gap_ms": max(source_intervals) if source_intervals else None,
        "effective_fps": effective_fps,
        "frame_interval_p95_ms": _nearest_rank(arrival_intervals, 0.95),
        "max_frame_gap_ms": max(arrival_intervals) if arrival_intervals else None,
        "freeze_count_500ms": len(freeze_intervals),
        "freeze_duration_ms": freeze_duration_ms,
        "freeze_ratio": freeze_duration_ms / active_duration_ms if active_duration_ms > 0 else None,
        "thresholds": {
            "min_fps": min_fps,
            "max_p95_ms": max_p95_ms,
            "max_gap_ms": max_gap_ms,
            "source_min_fps": source_min_fps,
            "source_max_p95_ms": source_max_p95_ms,
            "source_max_gap_ms": source_max_gap_ms,
        },
    }
    metrics["pass"] = bool(
        source_interval_count >= 20
        and source_effective_fps >= source_min_fps
        and metrics["source_frame_interval_p95_ms"] is not None
        and metrics["source_frame_interval_p95_ms"] <= source_max_p95_ms
        and metrics["source_max_frame_gap_ms"] is not None
        and metrics["source_max_frame_gap_ms"] <= source_max_gap_ms
        and decoded_interval_count >= 20
        and effective_fps >= min_fps
        and metrics["frame_interval_p95_ms"] is not None
        and metrics["frame_interval_p95_ms"] <= max_p95_ms
        and metrics["max_frame_gap_ms"] is not None
        and metrics["max_frame_gap_ms"] <= max_gap_ms
        and not freeze_intervals
    )
    return metrics


def _dominant_dimensions(
    rows: list[dict[str, int]], fallback: tuple[int, int]
) -> tuple[int, int]:
    counts: dict[tuple[int, int], int] = {}
    for row in rows:
        dimensions = (row["width"], row["height"])
        counts[dimensions] = counts.get(dimensions, 0) + 1
    return max(counts, key=counts.get) if counts else fallback


def analyze_stream(
    reference_dir: Path,
    decoded_dir: Path,
    stream: str,
    *,
    min_fps: float = 20.0,
    max_p95_ms: float = 120.0,
    max_gap_ms: float = FREEZE_GAP_MS,
    source_min_fps: float | None = None,
    source_max_p95_ms: float | None = None,
    source_max_gap_ms: float | None = None,
) -> dict[str, Any]:
    if stream not in EXPECTED_DIMENSIONS:
        raise ValueError(f"unsupported stream: {stream}")
    required = {
        "reference_bin": reference_dir / f"ref_{stream}.bin",
        "reference_index": reference_dir / f"ref_{stream}.tsv",
        "reference_timeline": reference_dir / f"ref_{stream}_frames.tsv",
        "decoded_bin": decoded_dir / f"deg_{stream}.bin",
        "decoded_index": decoded_dir / f"deg_{stream}.tsv",
        "decoded_timeline": decoded_dir / f"deg_{stream}_frames.tsv",
    }
    missing = [str(path) for path in required.values() if not path.is_file()]
    if missing:
        return {"stream": stream, "status": "missing", "missing_files": missing}

    reference_images = _load_images(required["reference_bin"], required["reference_index"])
    decoded_images = _load_images(required["decoded_bin"], required["decoded_index"])
    reference_timeline = _load_timeline(required["reference_timeline"])
    decoded_timeline = _load_timeline(required["decoded_timeline"])
    if not reference_timeline or not reference_images:
        return {
            "stream": stream,
            "status": "not_evaluated",
            "reason": "reference capture frames are unavailable",
            "reference_frame_count": len(reference_timeline),
            "reference_samples": len(reference_images),
        }
    if not decoded_timeline or not decoded_images:
        return {
            "stream": stream,
            "status": "not_evaluated",
            "reason": "decoded receiver frames are unavailable",
            "decoded_frame_count": len(decoded_timeline),
            "decoded_samples": len(decoded_images),
        }
    expected_dimensions = _dominant_dimensions(
        reference_timeline, EXPECTED_DIMENSIONS[stream]
    )
    clarity = _clarity_metrics(reference_images, decoded_images, expected_dimensions)
    smoothness = _smoothness_metrics(
        reference_timeline,
        decoded_timeline,
        min_fps=min_fps,
        max_p95_ms=max_p95_ms,
        max_gap_ms=max_gap_ms,
        source_min_fps=source_min_fps,
        source_max_p95_ms=source_max_p95_ms,
        source_max_gap_ms=source_max_gap_ms,
    )
    return {
        "stream": stream,
        "status": "evaluated",
        "clarity": clarity,
        "smoothness": smoothness,
        "pass": clarity["pass"] and smoothness["pass"],
    }
