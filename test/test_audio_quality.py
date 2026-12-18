from __future__ import annotations

import csv
import tempfile
import unittest
from pathlib import Path

import numpy as np

from test.analyzer.audio_quality import analyze_audio
from test.analyzer.quality_report import build_quality_report


def _write_audio(directory: Path, prefix: str, frames: list[np.ndarray]) -> None:
    payload = bytearray()
    lines = [[
        "capture_ms", "offset", "size", "sample_rate", "channels", "samples",
        "arrival_ms", "frame_id", "ssrc",
    ]]
    for frame_id, frame in enumerate(frames):
        raw = np.asarray(frame, dtype="<i2").tobytes()
        offset = len(payload)
        payload.extend(raw)
        capture_ms = frame_id * 20
        lines.append([
            capture_ms, offset, len(raw), 48000, 1, len(frame), capture_ms + 10,
            frame_id, 7 if prefix == "deg" else 0,
        ])
    (directory / f"{prefix}_audio.pcm").write_bytes(payload)
    with (directory / f"{prefix}_audio.tsv").open("w", encoding="utf-8", newline="") as handle:
        csv.writer(handle, delimiter="\t").writerows(lines)


class AudioQualityTests(unittest.TestCase):
    def test_pristine_pcm_passes(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            samples = np.arange(120 * 960, dtype=np.float64)
            tone = np.rint(5000 * np.sin(2 * np.pi * 440 * samples / 48000)).astype(np.int16)
            frames = list(tone.reshape(120, 960))
            _write_audio(root, "ref", frames)
            _write_audio(root, "deg", frames)
            result = analyze_audio(root, root)
            self.assertEqual("evaluated", result["status"])
            self.assertTrue(result["pass"])
            self.assertGreater(result["gain_compensated_snr_db"], 90.0)

    def test_clipped_pcm_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            frame = np.full(960, 32767, dtype=np.int16)
            frames = [frame.copy() for _ in range(120)]
            _write_audio(root, "ref", frames)
            _write_audio(root, "deg", frames)
            result = analyze_audio(root, root)
            self.assertFalse(result["pass"])
            self.assertEqual(1.0, result["clipping_ratio"])

    def test_missing_pcm_is_missing_not_zero(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_audio(Path(temp), Path(temp))
            self.assertEqual("missing", result["status"])
            self.assertIsNone(result["reference_frames"])

    def test_receiver_stall_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            samples = np.arange(120 * 960, dtype=np.float64)
            tone = np.rint(5000 * np.sin(2 * np.pi * 440 * samples / 48000)).astype(np.int16)
            frames = list(tone.reshape(120, 960))
            _write_audio(root, "ref", frames)
            _write_audio(root, "deg", frames)
            index = root / "deg_audio.tsv"
            with index.open("r", encoding="utf-8") as handle:
                rows = list(csv.reader(handle, delimiter="\t"))
            for row in rows[61:]:
                row[6] = str(int(row[6]) + 700)
            with index.open("w", encoding="utf-8", newline="") as handle:
                csv.writer(handle, delimiter="\t").writerows(rows)
            result = analyze_audio(root, root)
            self.assertFalse(result["pass"])
            self.assertEqual(1, result["stall_count_80ms"])

    def test_optional_dependency_is_not_reported_as_an_evaluated_metric(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            report = build_quality_report(Path(temp), Path(temp))
        for metric in ("pesq", "stoi", "vmaf"):
            item = report["optional_metrics"][metric]
            self.assertIsNone(item["value"])
            self.assertIn(item["status"], ("missing", "not_evaluated"))
            self.assertNotEqual("evaluated", item["status"])


if __name__ == "__main__":
    unittest.main()
