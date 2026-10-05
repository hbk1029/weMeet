from __future__ import annotations

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np

from test.analyze_acoustic_loop import (
    aligned_metrics,
    best_positive_lag,
    load_capture_diagnostics,
    rms,
    strongest_coupled_window,
)


class AcousticLoopAnalysisTests(unittest.TestCase):
    def test_detects_known_positive_acoustic_delay(self):
        generator = np.random.default_rng(20261005)
        reference = generator.normal(0.0, 1000.0, 48000)
        delay = 6240
        captured = np.concatenate((np.zeros(delay), reference))[: reference.size]

        estimated = best_positive_lag(reference, captured, max_lag=12000)

        self.assertLessEqual(abs(estimated - delay), 8)

    def test_aligned_metrics_distinguish_coupled_and_uncoupled_audio(self):
        generator = np.random.default_rng(4312)
        reference = generator.normal(0.0, 1200.0, 48000)
        delay = 4320
        captured = np.concatenate((np.zeros(delay), reference * 0.35))[: reference.size]
        active = np.ones(reference.size, dtype=bool)

        correlation, gain, captured_rms = aligned_metrics(
            reference, captured, delay, active
        )

        self.assertGreater(correlation, 0.999)
        self.assertAlmostEqual(0.35, gain, places=3)
        self.assertGreater(captured_rms, 300.0)

        uncoupled = generator.normal(0.0, 30.0, reference.size)
        uncoupled_correlation, _, _ = aligned_metrics(
            reference, uncoupled, delay, active
        )
        self.assertLess(abs(uncoupled_correlation), 0.02)

    def test_rms_removes_dc_offset(self):
        signal = np.array([1000.0, 1002.0, 998.0, 1000.0])
        self.assertAlmostEqual(np.sqrt(2.0), rms(signal))

    def test_selects_transient_coupling_before_upstream_suppression(self):
        generator = np.random.default_rng(9127)
        reference = generator.normal(0.0, 1200.0, 6 * 48000)
        delay = 4800
        captured = generator.normal(0.0, 5.0, reference.size)
        echo = np.concatenate((np.zeros(delay), reference * 0.2))[: reference.size]
        captured[: 2 * 48000] += echo[: 2 * 48000]
        active = np.ones(reference.size, dtype=bool)

        window = strongest_coupled_window(
            reference, captured, delay, active, 48000
        )

        self.assertLess(int(window["start"]), 2 * 48000)
        self.assertGreater(float(window["correlation"]), 0.99)
        self.assertGreater(float(window["rms"]), 200.0)

    def test_parses_endpoint_evidence_and_ignores_powershell_noise(self):
        with TemporaryDirectory() as directory:
            log = Path(directory) / "capture.log"
            log.write_text(
                "COREAUDIO_PLAYBACK_MUTED=0\n"
                "COREAUDIO_PLAYBACK_VOLUME_PERCENT=53.0\n"
                "COREAUDIO_PLAYBACK_METER_PEAK_PERCENT=43.96\n"
                "At run_acoustic_loop.ps1:58 char:9\n"
                "COREAUDIO_CAPTURE_MUTED=0\n"
                "RAW_CAPTURE_PEAK=102\n",
                encoding="utf-16",
            )

            diagnostics = load_capture_diagnostics(log)

        self.assertFalse(diagnostics["COREAUDIO_PLAYBACK_MUTED"])
        self.assertEqual(53.0, diagnostics["COREAUDIO_PLAYBACK_VOLUME_PERCENT"])
        self.assertEqual(43.96, diagnostics["COREAUDIO_PLAYBACK_METER_PEAK_PERCENT"])
        self.assertFalse(diagnostics["COREAUDIO_CAPTURE_MUTED"])
        self.assertEqual(102, diagnostics["RAW_CAPTURE_PEAK"])


if __name__ == "__main__":
    unittest.main()
