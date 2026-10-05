from __future__ import annotations

import io
import tempfile
import unittest
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

from test.media_quality import analyze_stream


class MediaQualityAnalysisTests(unittest.TestCase):
    def _write_stream(
        self,
        directory: Path,
        stem: str,
        size: tuple[int, int],
        arrivals: list[int],
        captures: list[int],
        blur_radius: float = 0.0,
    ) -> None:
        binary = bytearray()
        index_lines = ["capture_ms\toffset\tsize\twidth\theight\tarrival_ms"]
        timeline_lines = ["capture_ms\tarrival_ms\twidth\theight"]
        for frame_index, (capture_ms, arrival_ms) in enumerate(zip(captures, arrivals)):
            timeline_lines.append(f"{capture_ms}\t{arrival_ms}\t{size[0]}\t{size[1]}")
            if frame_index % 5:
                continue
            image = Image.new("RGB", size, (245, 247, 250))
            draw = ImageDraw.Draw(image)
            draw.rectangle((0, 0, size[0], max(20, size[1] // 10)), fill=(35, 61, 95))
            x = 40 + (frame_index * 17) % max(1, size[0] - 160)
            draw.rectangle((x, size[1] // 3, x + 100, size[1] // 3 + 80), fill=(60, 170, 120))
            draw.text((30, max(5, size[1] // 30)), f"FRAME {frame_index}", fill=(255, 255, 255))
            if blur_radius:
                image = image.filter(ImageFilter.GaussianBlur(blur_radius))
            encoded = io.BytesIO()
            image.save(encoded, format="PNG")
            png = encoded.getvalue()
            offset = len(binary)
            binary.extend(png)
            index_lines.append(
                f"{capture_ms}\t{offset}\t{len(png)}\t{size[0]}\t{size[1]}\t{arrival_ms}"
            )
        (directory / f"{stem}.bin").write_bytes(binary)
        (directory / f"{stem}.tsv").write_text("\n".join(index_lines) + "\n", encoding="utf-8")
        (directory / f"{stem}_frames.tsv").write_text(
            "\n".join(timeline_lines) + "\n", encoding="utf-8"
        )

    def _fixture(
        self,
        decoded_size=(1280, 720),
        stall=False,
        blur_radius=0.0,
        reference_size=(1280, 720),
    ):
        temp = tempfile.TemporaryDirectory()
        root = Path(temp.name)
        host = root / "host"
        guest = root / "guest"
        host.mkdir()
        guest.mkdir()
        captures = [index * 40 for index in range(30)]
        reference_arrivals = captures[:]
        decoded_arrivals = [value + 60 for value in captures]
        if stall:
            decoded_arrivals = [value + (700 if index >= 15 else 0) for index, value in enumerate(decoded_arrivals)]
        self._write_stream(host, "ref_screen", reference_size, reference_arrivals, captures)
        self._write_stream(
            guest,
            "deg_screen",
            decoded_size,
            decoded_arrivals,
            captures,
            blur_radius=blur_radius,
        )
        return temp, host, guest

    def test_pristine_stream_passes_clarity_and_smoothness(self):
        temp, host, guest = self._fixture()
        self.addCleanup(temp.cleanup)
        result = analyze_stream(host, guest, "screen")
        self.assertEqual("evaluated", result["status"])
        self.assertTrue(result["clarity"]["pass"])
        self.assertTrue(result["smoothness"]["pass"])

    def test_low_resolution_stream_fails_clarity(self):
        temp, host, guest = self._fixture(decoded_size=(640, 360))
        self.addCleanup(temp.cleanup)
        result = analyze_stream(host, guest, "screen")
        self.assertFalse(result["clarity"]["pass"])
        self.assertEqual(0.0, result["clarity"]["high_resolution_sample_rate"])

    def test_receiver_freeze_fails_smoothness(self):
        temp, host, guest = self._fixture(stall=True)
        self.addCleanup(temp.cleanup)
        result = analyze_stream(host, guest, "screen")
        self.assertFalse(result["smoothness"]["pass"])
        self.assertEqual(1, result["smoothness"]["freeze_count_500ms"])

    def test_same_resolution_blur_fails_clarity(self):
        temp, host, guest = self._fixture(blur_radius=1.5)
        self.addCleanup(temp.cleanup)
        result = analyze_stream(host, guest, "screen")
        self.assertEqual(1.0, result["clarity"]["high_resolution_sample_rate"])
        self.assertFalse(result["clarity"]["pass"])
        self.assertLess(result["clarity"]["edge_preservation_mean"], 0.65)

    def test_physical_16_by_10_reference_sets_dynamic_resolution_gate(self):
        temp, host, guest = self._fixture(
            decoded_size=(1920, 1200), reference_size=(1920, 1200)
        )
        self.addCleanup(temp.cleanup)
        result = analyze_stream(host, guest, "screen")
        self.assertEqual([1920, 1200], result["clarity"]["expected_resolution"])
        self.assertTrue(result["clarity"]["pass"])

    def test_hardware_cadence_threshold_is_a_failing_gate(self):
        temp, host, guest = self._fixture()
        self.addCleanup(temp.cleanup)
        result = analyze_stream(
            host,
            guest,
            "screen",
            min_fps=30.0,
            max_p95_ms=35.0,
            max_gap_ms=35.0,
        )
        self.assertFalse(result["smoothness"]["pass"])
        self.assertEqual(30.0, result["smoothness"]["thresholds"]["min_fps"])
        self.assertGreater(result["smoothness"]["frame_interval_p95_ms"], 35.0)

    def test_source_and_receiver_cadence_have_independent_hard_gates(self):
        temp, host, guest = self._fixture()
        self.addCleanup(temp.cleanup)
        result = analyze_stream(
            host,
            guest,
            "screen",
            min_fps=20.0,
            max_p95_ms=80.0,
            max_gap_ms=100.0,
            source_min_fps=30.0,
            source_max_p95_ms=35.0,
            source_max_gap_ms=35.0,
        )
        self.assertFalse(result["smoothness"]["pass"])
        self.assertEqual(
            30.0, result["smoothness"]["thresholds"]["source_min_fps"]
        )


if __name__ == "__main__":
    unittest.main()
