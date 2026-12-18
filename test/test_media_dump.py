from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from test.analyzer.media_dump import build_summary
from test.fixtures.generate_media import generate_fixture


class MediaDumpTests(unittest.TestCase):
    def test_generated_reference_and_receiver_contract_is_complete(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            reference = root / "reference"
            receiver = root / "receiver"
            generate_fixture(reference, duration_seconds=2)
            receiver.mkdir()
            for stream in ("audio", "camera", "screen"):
                suffixes = (".pcm", ".tsv") if stream == "audio" else (".bin", ".tsv", "_frames.tsv")
                for suffix in suffixes:
                    source = reference / f"ref_{stream}{suffix}"
                    target = receiver / f"deg_{stream}{suffix}"
                    target.write_bytes(source.read_bytes())
            summary = build_summary(reference, receiver)
            self.assertEqual("complete", summary["status"])
            self.assertEqual(100, summary["reference"]["audio"]["frame_count"])
            self.assertEqual(0, summary["reference"]["audio"]["frame_id_start"])
            self.assertEqual(99, summary["reference"]["audio"]["frame_id_end"])
            self.assertEqual(50, summary["receiver"]["camera"]["timeline_frame_count"])

    def test_missing_receiver_evidence_is_not_zero_or_complete(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            reference = root / "reference"
            receiver = root / "receiver"
            generate_fixture(reference, duration_seconds=2)
            receiver.mkdir()
            summary = build_summary(reference, receiver)
            self.assertEqual("not_evaluated", summary["status"])
            self.assertEqual("missing", summary["receiver"]["audio"]["status"])
            self.assertNotIn("frame_count", summary["receiver"]["audio"])

    def test_overlapping_payload_offsets_are_invalid(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            reference = root / "reference"
            receiver = root / "receiver"
            generate_fixture(reference, duration_seconds=2)
            receiver.mkdir()
            for stream in ("audio", "camera", "screen"):
                suffixes = ((".pcm", ".tsv") if stream == "audio"
                            else (".bin", ".tsv", "_frames.tsv"))
                for suffix in suffixes:
                    (receiver / f"deg_{stream}{suffix}").write_bytes(
                        (reference / f"ref_{stream}{suffix}").read_bytes()
                    )
            audio_index = receiver / "deg_audio.tsv"
            lines = audio_index.read_text(encoding="utf-8").splitlines()
            fields = lines[2].split("\t")
            fields[1] = "0"
            lines[2] = "\t".join(fields)
            audio_index.write_text("\n".join(lines) + "\n", encoding="utf-8")

            summary = build_summary(reference, receiver)
            self.assertEqual("invalid", summary["status"])
            self.assertEqual("invalid", summary["receiver"]["audio"]["status"])
            self.assertTrue(any("contiguous offset" in issue
                                for issue in summary["receiver"]["audio"]["issues"]))


if __name__ == "__main__":
    unittest.main()
