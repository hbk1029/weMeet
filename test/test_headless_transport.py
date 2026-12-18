from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from test.analyzer.headless_transport import analyze_transport_continuity


def write_jsonl(path: Path, rows: list[dict[str, object]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        "".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8"
    )


class HeadlessTransportContinuityTest(unittest.TestCase):
    def build_run(self, root: Path, *, seconds: int = 60, zero_at: int | None = None) -> Path:
        run_dir = root / "run"
        scenario = {
            "name": "continuity_fixture",
            "users": 2,
            "publishers": 2,
            "video_publishers": 0,
            "duration_seconds": seconds,
            "transport_min_duration_seconds": seconds - 5,
        }
        (run_dir / "config.json").parent.mkdir(parents=True, exist_ok=True)
        (run_dir / "config.json").write_text(json.dumps(scenario), encoding="utf-8")
        for index, user_id in enumerate((101, 102)):
            peer_ssrc = 2002 if index == 0 else 2001
            own_ssrc = 2001 if index == 0 else 2002
            write_jsonl(run_dir / f"client-{index}" / "events.jsonl", [
                {"event_name": "login_success", "user_id": user_id},
                {"event_name": "publish_begin", "user_id": user_id,
                 "ssrc": own_ssrc, "stream_type": "audio"},
            ])
            qos: list[dict[str, object]] = []
            for second in range(seconds):
                timestamp = second * 1_000_000
                send_packets = 0 if zero_at == second else 50
                qos.extend([
                    {"direction": "send", "ssrc": own_ssrc,
                     "stream_type": "audio",
                     "packets_sent": send_packets,
                     "monotonic_timestamp_us": timestamp},
                    {"direction": "receive", "ssrc": peer_ssrc,
                     "stream_type": "audio",
                     "packets_received": 50,
                     "monotonic_timestamp_us": timestamp},
                ])
            write_jsonl(run_dir / f"client-{index}" / "qos.jsonl", qos)
        return run_dir

    def test_complete_per_ssrc_evidence_passes(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_transport_continuity(
                self.build_run(Path(temp))
            )
        self.assertTrue(result["pass"])
        self.assertEqual(4, result["stream_checks"])
        self.assertEqual(4, len(result["checks"]))
        self.assertTrue(all(check["packets_total"] > 0 for check in result["checks"]))

    def test_mid_run_zero_window_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_transport_continuity(
                self.build_run(Path(temp), zero_at=20)
            )
        self.assertFalse(result["pass"])
        self.assertGreater(result["failed_stream_checks"], 0)

    def test_startup_zero_can_only_use_explicit_duration_grace(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_transport_continuity(
                self.build_run(Path(temp), zero_at=2)
            )
        self.assertTrue(result["pass"])
        self.assertEqual(4, result["stream_checks"])
        self.assertTrue(all(
            check["longest_continuous_coverage_seconds"] >= 55
            for check in result["checks"]
        ))

    def test_video_send_without_subscriber_receive_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            run_dir = self.build_run(Path(temp))
            config = json.loads((run_dir / "config.json").read_text(encoding="utf-8"))
            config["video_publishers"] = 1
            (run_dir / "config.json").write_text(json.dumps(config), encoding="utf-8")

            event_path = run_dir / "client-0" / "events.jsonl"
            with event_path.open("a", encoding="utf-8") as handle:
                for ssrc, stream_type in ((3001, "camera"), (3002, "screen")):
                    handle.write(json.dumps({
                        "event_name": "publish_begin", "user_id": 101,
                        "ssrc": ssrc, "stream_type": stream_type,
                    }) + "\n")
            qos_path = run_dir / "client-0" / "qos.jsonl"
            with qos_path.open("a", encoding="utf-8") as handle:
                for second in range(60):
                    for ssrc, stream_type in ((3001, "camera"), (3002, "screen")):
                        handle.write(json.dumps({
                            "direction": "send", "ssrc": ssrc,
                            "stream_type": stream_type,
                            "packets_sent": 10,
                            "monotonic_timestamp_us": second * 1_000_000,
                        }) + "\n")
            result = analyze_transport_continuity(run_dir)
        self.assertFalse(result["pass"])
        self.assertEqual(2, result["failed_stream_checks"])
        self.assertTrue(all(check["direction"] == "receive"
                            for check in result["failures"]))

    def test_wrong_payload_type_does_not_satisfy_a_stream_path(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            run_dir = self.build_run(Path(temp))
            qos_path = run_dir / "client-1" / "qos.jsonl"
            rows = [json.loads(line) for line in qos_path.read_text(
                encoding="utf-8"
            ).splitlines()]
            for row in rows:
                if row["direction"] == "receive" and row["ssrc"] == 2001:
                    row["stream_type"] = "camera"
            write_jsonl(qos_path, rows)

            result = analyze_transport_continuity(run_dir)

        self.assertFalse(result["pass"])
        self.assertTrue(any(
            check["user_id"] == 102
            and check["ssrc"] == 2001
            and check["direction"] == "receive"
            for check in result["failures"]
        ))
        self.assertEqual(1, result["failed_stream_checks"])

    def test_short_evidence_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            run_dir = self.build_run(Path(temp), seconds=40)
            config = json.loads((run_dir / "config.json").read_text(encoding="utf-8"))
            config["duration_seconds"] = 60
            config["transport_min_duration_seconds"] = 55
            (run_dir / "config.json").write_text(json.dumps(config), encoding="utf-8")
            result = analyze_transport_continuity(run_dir)
        self.assertFalse(result["pass"])

    def test_short_default_keeps_setup_grace_but_requires_continuity(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            run_dir = self.build_run(Path(temp), seconds=120)
            config = json.loads((run_dir / "config.json").read_text(encoding="utf-8"))
            config.pop("transport_min_duration_seconds")
            (run_dir / "config.json").write_text(json.dumps(config), encoding="utf-8")
            result = analyze_transport_continuity(run_dir)
        self.assertTrue(result["pass"])
        self.assertEqual(110.0, result["minimum_duration_seconds"])


if __name__ == "__main__":
    unittest.main()
