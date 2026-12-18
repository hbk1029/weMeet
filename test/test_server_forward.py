from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from test.analyzer.server_forward import analyze_server_forward


def write_jsonl(path: Path, rows: list[dict[str, object]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")


class ServerForwardEvidenceTest(unittest.TestCase):
    def build_run(
        self,
        root: Path,
        *,
        omit_route: bool = False,
        telemetry_drop: bool = False,
    ) -> Path:
        run_dir = root / "run"
        run_dir.mkdir(parents=True)
        (run_dir / "config.json").write_text(json.dumps({
            "name": "server_forward_fixture",
            "users": 2,
            "publishers": 2,
            "video_publishers": 0,
            "duration_seconds": 60,
            "transport_min_duration_seconds": 55,
        }), encoding="utf-8")
        for index, (user_id, ssrc) in enumerate(((101, 2001), (102, 2002))):
            write_jsonl(run_dir / f"client-{index}" / "events.jsonl", [
                {"event_name": "login_success", "user_id": user_id},
                {"event_name": "publish_begin", "user_id": user_id,
                 "ssrc": ssrc, "stream_type": "audio"},
            ])

        rows: list[dict[str, object]] = []
        for second in range(60):
            timestamp = second * 1_000_000
            for sender, subscriber, ssrc in ((101, 102, 2001), (102, 101, 2002)):
                rows.append({
                    "event_name": "server_receive_snapshot",
                    "user_id": sender,
                    "ssrc": ssrc,
                    "stream_type": "audio",
                    "packets_received": 50,
                    "monotonic_timestamp_us": timestamp,
                })
                if not (omit_route and sender == 101):
                    rows.append({
                        "event_name": "server_forward_snapshot",
                        "user_id": sender,
                        "subscriber_id": subscriber,
                        "ssrc": ssrc,
                        "stream_type": "audio",
                        "packets_forwarded": 50,
                        "send_errors": 0,
                        "monotonic_timestamp_us": timestamp,
                    })
            rows.append({
                "event_name": "server_udp_socket_snapshot",
                "packets_received": 100,
                "packets_forwarded": 100,
                "send_errors": 0,
                "monotonic_timestamp_us": timestamp,
            })
        if telemetry_drop:
            rows.append({
                "event_name": "telemetry_queue_drop",
                "result": "dropped",
                "monotonic_timestamp_us": 60_000_000,
            })
        write_jsonl(run_dir / "server" / "events.jsonl", rows)
        return run_dir

    def test_complete_receive_and_forward_windows_pass(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_server_forward(self.build_run(Path(temp)))
        self.assertTrue(result["pass"])
        self.assertEqual(2, result["publisher_streams"])
        self.assertEqual(2, result["forward_routes"])
        self.assertEqual(0, result["server_send_errors_total"])

    def test_missing_subscriber_route_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_server_forward(
                self.build_run(Path(temp), omit_route=True)
            )
        self.assertFalse(result["pass"])
        self.assertEqual(1, result["failed_checks"])

    def test_telemetry_queue_drop_fails_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            result = analyze_server_forward(
                self.build_run(Path(temp), telemetry_drop=True)
            )
        self.assertFalse(result["pass"])
        self.assertEqual(1, result["server_telemetry_drop_events"])
        self.assertIn("telemetry queue", result["issues"][0])


if __name__ == "__main__":
    unittest.main()
