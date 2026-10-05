from __future__ import annotations

import argparse
import json
import math
import re
import wave
from pathlib import Path

import numpy as np


def load_wave(path: Path) -> tuple[int, np.ndarray]:
    with wave.open(str(path), "rb") as handle:
        if handle.getnchannels() != 1 or handle.getsampwidth() != 2:
            raise ValueError(f"expected mono S16 WAV: {path}")
        rate = handle.getframerate()
        samples = np.frombuffer(handle.readframes(handle.getnframes()), dtype="<i2")
    return rate, samples.astype(np.float64)


def rms(signal: np.ndarray) -> float:
    if signal.size == 0:
        return 0.0
    centered = signal - float(signal.mean())
    return float(np.sqrt(np.mean(centered * centered)))


def load_capture_diagnostics(path: Path) -> dict[str, str | float | int | bool | None]:
    diagnostics: dict[str, str | float | int | bool | None] = {}
    if not path.exists():
        return diagnostics
    raw_log = path.read_bytes()
    if raw_log.startswith((b"\xff\xfe", b"\xfe\xff")):
        log_text = raw_log.decode("utf-16", errors="replace")
    elif b"\x00" in raw_log[:128]:
        log_text = raw_log.decode("utf-16-le", errors="replace")
    else:
        log_text = raw_log.decode("utf-8-sig", errors="replace")
    numeric_keys = {
        "COREAUDIO_PLAYBACK_STATE": int,
        "COREAUDIO_PLAYBACK_MUTED": int,
        "COREAUDIO_PLAYBACK_VOLUME_PERCENT": float,
        "COREAUDIO_PLAYBACK_METER_PEAK_PERCENT": float,
        "COREAUDIO_CAPTURE_STATE": int,
        "COREAUDIO_CAPTURE_MUTED": int,
        "COREAUDIO_CAPTURE_VOLUME_PERCENT": float,
        "RAW_CAPTURE_PEAK": int,
        "RAW_CAPTURE_RMS": float,
    }
    for line in log_text.splitlines():
        match = re.match(r"^([A-Z0-9_]+)=(.+)$", line.strip())
        if not match:
            continue
        key, value = match.groups()
        converter = numeric_keys.get(key)
        if converter is not None:
            try:
                diagnostics[key] = converter(value)
            except ValueError:
                diagnostics[key] = None
        elif key.startswith("COREAUDIO_") or key in {
            "PLAYBACK_DEVICE", "CAPTURE_DEVICE", "ACOUSTIC_CAPTURE"
        }:
            diagnostics[key] = value
    for key in ("COREAUDIO_PLAYBACK_MUTED", "COREAUDIO_CAPTURE_MUTED"):
        if isinstance(diagnostics.get(key), int):
            diagnostics[key] = diagnostics[key] != 0
    return diagnostics


def best_positive_lag(reference: np.ndarray, captured: np.ndarray, max_lag: int) -> int:
    downsample = 8
    ref = reference[::downsample]
    cap = captured[::downsample]
    ref = ref - ref.mean()
    cap = cap - cap.mean()
    fft_size = 1 << (len(ref) + len(cap) - 1).bit_length()
    correlation = np.fft.irfft(
        np.fft.rfft(cap, fft_size) * np.conj(np.fft.rfft(ref, fft_size)),
        fft_size,
    )
    search = correlation[: max_lag // downsample + 1]
    return int(np.argmax(np.abs(search))) * downsample


def aligned_metrics(
    reference: np.ndarray, captured: np.ndarray, lag: int, active: np.ndarray
) -> tuple[float, float, float]:
    indices = np.flatnonzero(active)
    if indices.size == 0:
        return 0.0, 0.0, 0.0
    start = int(indices[0])
    end = int(indices[-1]) + 1
    capture_start = start + lag
    capture_end = min(end + lag, captured.size)
    end = min(end, capture_end - lag)
    if end <= start:
        return 0.0, 0.0, 0.0
    ref = reference[start:end]
    deg = captured[capture_start:capture_start + ref.size]
    ref = ref - ref.mean()
    deg = deg - deg.mean()
    denominator = math.sqrt(float(np.dot(ref, ref)) * float(np.dot(deg, deg)))
    correlation = float(np.dot(ref, deg) / denominator) if denominator else 0.0
    reference_power = float(np.dot(ref, ref))
    gain = float(np.dot(ref, deg) / reference_power) if reference_power else 0.0
    return correlation, gain, rms(deg)


def strongest_coupled_window(
    reference: np.ndarray,
    captured: np.ndarray,
    lag: int,
    active: np.ndarray,
    sample_rate: int,
    window_seconds: float = 1.0,
    step_seconds: float = 0.25,
) -> dict[str, float | int]:
    active_indices = np.flatnonzero(active)
    if active_indices.size == 0:
        return {"start": 0, "end": 0, "correlation": 0.0, "gain": 0.0, "rms": 0.0}
    window = max(1, int(sample_rate * window_seconds))
    step = max(1, int(sample_rate * step_seconds))
    first = int(active_indices[0])
    last = int(active_indices[-1]) + 1
    starts = list(range(first, max(first + 1, last - window + 1), step))
    final_start = max(first, last - window)
    if not starts or starts[-1] != final_start:
        starts.append(final_start)

    best: dict[str, float | int] | None = None
    best_score = -1.0
    for start in starts:
        end = min(last, start + window)
        mask = np.zeros(active.shape, dtype=bool)
        mask[start:end] = active[start:end]
        correlation, gain, window_rms = aligned_metrics(
            reference, captured, lag, mask
        )
        # Correlated energy favors a real loudspeaker reference over a chance
        # correlation in a nearly silent, upstream-suppressed window.
        score = abs(correlation) * window_rms
        if score > best_score:
            best_score = score
            best = {
                "start": start,
                "end": end,
                "correlation": correlation,
                "gain": gain,
                "rms": window_rms,
            }
    assert best is not None
    return best


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-dir", type=Path, required=True)
    args = parser.parse_args()
    run_dir = args.run_dir.resolve()
    rate_ref, reference = load_wave(run_dir / "reference.wav")
    rate_raw, raw = load_wave(run_dir / "mic_raw.wav")
    rate_processed, processed = load_wave(run_dir / "mic_processed.wav")
    if len({rate_ref, rate_raw, rate_processed}) != 1 or rate_ref != 48000:
        raise ValueError("acoustic WAV sample rates must all be 48000 Hz")

    sample_count = min(raw.size, processed.size)
    raw = raw[:sample_count]
    processed = processed[:sample_count]
    max_lag = min(rate_ref, max(0, sample_count - 1))
    lag = best_positive_lag(reference, raw, max_lag)
    active = np.abs(reference) >= 150.0
    full_raw_corr, _, full_raw_rms = aligned_metrics(reference, raw, lag, active)
    full_processed_corr, _, full_processed_rms = aligned_metrics(
        reference, processed, lag, active
    )
    coupled_window = strongest_coupled_window(
        reference, raw, lag, active, rate_ref
    )
    window_active = np.zeros(active.shape, dtype=bool)
    window_active[int(coupled_window["start"]):int(coupled_window["end"])] = active[
        int(coupled_window["start"]):int(coupled_window["end"])
    ]
    raw_corr = float(coupled_window["correlation"])
    raw_gain = float(coupled_window["gain"])
    raw_rms = float(coupled_window["rms"])
    processed_corr, processed_gain, processed_rms = aligned_metrics(
        reference, processed, lag, window_active
    )
    baseline_end = min(sample_count, int(rate_ref * 0.75))
    baseline_rms = rms(raw[:baseline_end])
    active_lift = raw_rms / max(baseline_rms, 1e-9)
    power_erle_db = 20.0 * math.log10(max(raw_rms, 1e-9) / max(processed_rms, 1e-9))
    projection_suppression_db = 20.0 * math.log10(
        max(abs(raw_gain), 1e-9) / max(abs(processed_gain), 1e-9)
    )

    correlation_gate_passed = abs(raw_corr) >= 0.08
    active_lift_gate_passed = active_lift >= 1.5
    raw_rms_gate_passed = raw_rms >= 80.0
    coupled = (
        correlation_gate_passed
        and active_lift_gate_passed
        and raw_rms_gate_passed
    )
    passed = bool(
        coupled
        and projection_suppression_db >= 3.0
        and abs(processed_corr) <= abs(raw_corr) * 0.85
    )
    status = "PASS" if passed else ("FAIL" if coupled else "NOT_EVALUATED")
    diagnostics = load_capture_diagnostics(run_dir / "capture.log")
    reason = None
    if not coupled:
        playback_meter = diagnostics.get("COREAUDIO_PLAYBACK_METER_PEAK_PERCENT")
        endpoints_active = (
            diagnostics.get("COREAUDIO_PLAYBACK_MUTED") is False
            and diagnostics.get("COREAUDIO_CAPTURE_MUTED") is False
            and isinstance(playback_meter, (int, float))
            and playback_meter >= 5.0
        )
        reason = (
            "The playback endpoint was active and metered, but the raw microphone "
            "PCM did not contain reliable coupling; physical isolation or upstream "
            "audio processing prevented production AEC evaluation."
            if endpoints_active
            else "No reliable loudspeaker-to-microphone coupling was detected; "
            "check speaker output, microphone input, volume, and headphone routing."
        )
    elif not passed:
        reason = "Physical coupling was detected, but production AEC did not meet suppression gates."

    payload = {
        "result": status,
        "reason": reason,
        "sample_rate": rate_ref,
        "captured_samples": int(sample_count),
        "acoustic_delay_ms": lag * 1000.0 / rate_ref,
        "evaluation_window_start_ms": int(coupled_window["start"]) * 1000.0 / rate_ref,
        "evaluation_window_end_ms": int(coupled_window["end"]) * 1000.0 / rate_ref,
        "raw_reference_correlation": raw_corr,
        "processed_reference_correlation": processed_corr,
        "raw_projection_gain": raw_gain,
        "processed_projection_gain": processed_gain,
        "raw_rms": raw_rms,
        "processed_rms": processed_rms,
        "baseline_rms": baseline_rms,
        "active_to_baseline_ratio": active_lift,
        "power_erle_db": power_erle_db if coupled else None,
        "projection_suppression_db": projection_suppression_db if coupled else None,
        "full_active_raw_reference_correlation": full_raw_corr,
        "full_active_processed_reference_correlation": full_processed_corr,
        "full_active_raw_rms": full_raw_rms,
        "full_active_processed_rms": full_processed_rms,
        "gates": {
            "coupling_min_abs_correlation": 0.08,
            "coupling_min_active_to_baseline_ratio": 1.5,
            "coupling_min_raw_rms": 80.0,
            "min_projection_suppression_db": 3.0,
            "max_processed_correlation_ratio": 0.85,
        },
        "coupling_gate_results": {
            "absolute_correlation": correlation_gate_passed,
            "active_to_baseline_ratio": active_lift_gate_passed,
            "raw_rms": raw_rms_gate_passed,
        },
        "endpoint_diagnostics": diagnostics,
        "evidence": {
            "reference": str(run_dir / "reference.wav"),
            "microphone_raw": str(run_dir / "mic_raw.wav"),
            "microphone_processed": str(run_dir / "mic_processed.wav"),
        },
    }
    (run_dir / "report.json").write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    lines = [
        f"# WeMeet acoustic loop: {status}",
        "",
        "| Metric | Value |",
        "|---|---:|",
        f"| Acoustic delay | {payload['acoustic_delay_ms']:.1f} ms |",
        f"| Evaluation window | {payload['evaluation_window_start_ms']:.0f}-{payload['evaluation_window_end_ms']:.0f} ms |",
        f"| Raw reference correlation | {raw_corr:.4f} |",
        f"| Processed reference correlation | {processed_corr:.4f} |",
        f"| Active / baseline RMS | {active_lift:.2f}x |",
        f"| Coupling correlation gate | {'PASS' if correlation_gate_passed else 'FAIL'} |",
        f"| Coupling active/baseline gate | {'PASS' if active_lift_gate_passed else 'FAIL'} |",
        f"| Coupling raw RMS gate | {'PASS' if raw_rms_gate_passed else 'FAIL'} |",
        f"| Power ERLE | {power_erle_db:.2f} dB |" if coupled else "| Power ERLE | not evaluated |",
        f"| Echo projection suppression | {projection_suppression_db:.2f} dB |" if coupled else "| Echo projection suppression | not evaluated |",
        "",
        "Physical evidence: `reference.wav`, `mic_raw.wav`, and `mic_processed.wav`.",
    ]
    diagnostic_rows = [
        ("Playback device", diagnostics.get("PLAYBACK_DEVICE")),
        ("Playback muted", diagnostics.get("COREAUDIO_PLAYBACK_MUTED")),
        ("Playback volume", diagnostics.get("COREAUDIO_PLAYBACK_VOLUME_PERCENT")),
        ("Playback meter peak", diagnostics.get("COREAUDIO_PLAYBACK_METER_PEAK_PERCENT")),
        ("Capture device", diagnostics.get("CAPTURE_DEVICE")),
        ("Capture muted", diagnostics.get("COREAUDIO_CAPTURE_MUTED")),
        ("Capture volume", diagnostics.get("COREAUDIO_CAPTURE_VOLUME_PERCENT")),
        ("Whole-capture raw peak", diagnostics.get("RAW_CAPTURE_PEAK")),
        ("Whole-capture raw RMS", diagnostics.get("RAW_CAPTURE_RMS")),
    ]
    if any(value is not None for _, value in diagnostic_rows):
        lines.extend(["", "Endpoint evidence:", "", "| Diagnostic | Value |", "|---|---:|"])
        for label, value in diagnostic_rows:
            if value is not None:
                lines.append(f"| {label} | {value} |")
    if reason:
        lines.extend(["", f"Reason: {reason}"])
    (run_dir / "report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"ACOUSTIC_LOOP={status}")
    print(run_dir / "report.md")
    return 0 if status == "PASS" else (2 if status == "NOT_EVALUATED" else 1)


if __name__ == "__main__":
    raise SystemExit(main())
