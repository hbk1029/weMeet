from __future__ import annotations

import csv
import io
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from test.analyzer.av_sync import analyze_av_sync
from test.fixtures.generate_media import generate_fixture


class AvSyncAnalyzerTest(unittest.TestCase):
    def _write_evidence(
        self, directory: Path, offset_ms: int, capture_skew_ms: int = 0
    ) -> None:
        audio = bytearray()
        with (directory / "play_audio.tsv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.writer(handle, delimiter="\t")
            writer.writerow(("capture_ms", "offset", "size", "sample_rate", "channels",
                             "samples", "arrival_ms", "frame_id", "ssrc"))
            frame_id = 0
            for cue in range(1, 7):
                capture_ms = cue * 2000
                t = np.arange(960) / 48000.0
                samples = (4200 * np.sin(2 * np.pi * 440 * t)
                           + 2600 * np.sin(2 * np.pi * 1000 * t)).astype("<i2")
                payload = samples.tobytes()
                writer.writerow((capture_ms, len(audio), len(payload), 48000, 1, 960,
                                 10000 + cue * 2000, frame_id, 42))
                audio.extend(payload)
                frame_id += 1
        (directory / "play_audio.pcm").write_bytes(audio)

        video = bytearray()
        with (directory / "present_screen.tsv").open("w", encoding="utf-8", newline="") as handle:
            writer = csv.writer(handle, delimiter="\t")
            writer.writerow(("capture_ms", "offset", "size", "width", "height",
                             "arrival_ms", "frame_id"))
            for cue in range(1, 7):
                image = Image.new("RGB", (1280, 720), (245, 247, 250))
                pixels = np.asarray(image).copy()
                pixels[88:200, 1144:1256] = 0
                pixels[104:184, 1160:1240] = 255
                output = io.BytesIO()
                Image.fromarray(pixels).save(output, format="PNG")
                payload = output.getvalue()
                video_capture_ms = cue * 2000 + capture_skew_ms
                writer.writerow((video_capture_ms, len(video), len(payload), 1280, 720,
                                 10000 + video_capture_ms + offset_ms, cue - 1))
                video.extend(payload)
        (directory / "present_screen.bin").write_bytes(video)

    def test_presentation_alignment_passes(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            self._write_evidence(directory, 20)
            result = analyze_av_sync(directory)
            self.assertEqual("evaluated", result["status"])
            self.assertTrue(result["pass"])
            self.assertEqual(20.0, result["av_sync_offset_ms"]["p95"])
            self.assertEqual("not_evaluated", result["cross_machine_e2e_delay"]["status"])

    def test_out_of_window_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            self._write_evidence(directory, 80)
            result = analyze_av_sync(directory)
            self.assertEqual("evaluated", result["status"])
            self.assertFalse(result["pass"])

    def test_capture_timer_skew_is_not_misreported_as_sync_offset(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            self._write_evidence(directory, 20, capture_skew_ms=35)
            result = analyze_av_sync(directory)
            self.assertTrue(result["pass"])
            self.assertEqual(20.0, result["av_sync_offset_ms"]["p95"])
            self.assertEqual(35.0, result["samples"][0]["capture_skew_ms"])

    def test_missing_stays_missing(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_av_sync(Path(temp))
            self.assertEqual("missing", result["status"])
            self.assertIsNone(result["pass"])

    def test_standard_media_fixture_matches_sync_analyzer_contract(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            reference = directory / "reference"
            generate_fixture(reference, duration_seconds=4)
            for source_name, target_name in (
                ("ref_audio.pcm", "play_audio.pcm"),
                ("ref_audio.tsv", "play_audio.tsv"),
                ("ref_screen.bin", "present_screen.bin"),
                ("ref_screen.tsv", "present_screen.tsv"),
            ):
                (directory / target_name).write_bytes(
                    (reference / source_name).read_bytes()
                )
            result = analyze_av_sync(directory, minimum_cues=2)
            self.assertEqual("evaluated", result["status"])
            self.assertTrue(result["pass"])
            self.assertEqual(2, result["matched_cue_count"])
            self.assertEqual(0.0, result["av_sync_offset_ms"]["p95"])


if __name__ == "__main__":
    unittest.main()
