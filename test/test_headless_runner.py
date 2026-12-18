from __future__ import annotations

import importlib.util
import json
import socket
import struct
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock


RUNNER = Path(__file__).parent / "headless-client" / "runner.py"
SPEC = importlib.util.spec_from_file_location("wemeet_headless_runner", RUNNER)
assert SPEC and SPEC.loader
module = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = module
SPEC.loader.exec_module(module)


class HeadlessRunnerTest(unittest.TestCase):
    def test_scenarios_validate(self) -> None:
        scenario = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_baseline_2_users.json")
        self.assertEqual(2, scenario["users"])
        lifecycle = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_churn_100.json")
        self.assertEqual("graceful_churn", lifecycle["lifecycle_mode"])
        self.assertEqual(100, lifecycle["cycles"])
        stopped = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_stop_udp_receiver.json")
        self.assertEqual(7, stopped["stop_udp_receiver_index"])
        reconnect = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_reconnect.json")
        self.assertEqual(1, reconnect["reconnect_client_index"])
        toggles = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_media_toggle.json")
        self.assertEqual(6, len(toggles["media_toggles"]))
        soak = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_room_8_users_2_video_60m.json")
        self.assertEqual(8, soak["users"])
        self.assertEqual(2, soak["video_publishers"])
        self.assertEqual(3600, soak["duration_seconds"])
        restart = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_server_restart_recovery.json")
        self.assertEqual(30, restart["reconnect_all_at_seconds"])
        self.assertEqual(10000, restart["reconnect_all_pause_ms"])

    def test_impairment_scenario_skips_continuity_gate(self) -> None:
        scenario = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_stop_udp_receiver.json")
        result = module.analyze_transport_continuity(Path("missing-run"), scenario)
        self.assertEqual("not_applicable", result["status"])
        self.assertTrue(result["pass"])

    def test_server_evidence_scenario_rejects_direct_execution(self) -> None:
        scenario = Path(__file__).parent / "scenarios" / (
            "headless_room_8_users_2_video_smoke.json")
        with mock.patch.object(sys, "argv", [
            "runner.py", "--scenario", str(scenario),
        ]):
            with self.assertRaises(SystemExit) as raised:
                module.main()
        self.assertEqual(2, raised.exception.code)

    def test_lifecycle_percentile(self) -> None:
        self.assertEqual(2.5, module.percentile([1.0, 2.0, 3.0, 4.0], 50))
        self.assertIsNone(module.percentile([], 95))

    def test_rtp_header_uses_network_byte_order(self) -> None:
        packet = module.pack_rtp(96, 0x1234, 0x55667788, 0x10203040, b"abc")
        self.assertEqual((0x80, 0xE0, 0x1234, 0x55667788, 0x10203040),
                         struct.unpack("!BBHII", packet[:12]))
        self.assertEqual(b"abc", packet[12:])

    def test_video_publishers_use_sfu_default_high_layer(self) -> None:
        scenario = module.load_scenario(
            Path(__file__).parent / "scenarios" / "headless_room_8_users_2_video.json")
        ssrcs = {
            "audio": 1,
            "camera_low": 2,
            "camera_high": 3,
            "screen_low": 4,
            "screen_high": 5,
        }
        plan = module.publisher_stream_plan(0, ssrcs, scenario)
        self.assertEqual(
            [(1, module.PT_OPUS), (3, module.PT_H264), (5, module.PT_SCREEN)],
            [(ssrc, payload_type) for ssrc, payload_type, _rate, _size in plan],
        )

    def test_resource_sampler_records_process_and_socket_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            client = module.HeadlessClient(
                0,
                {"account": "fixture", "password": "fixture"},
                "127.0.0.1",
                8080,
                8081,
                "resource-fixture",
                root / "client-0",
                threading.Event(),
            )
            client.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            client.udp.bind(("127.0.0.1", 0))
            sampler = module.ResourceSampler(root / "resources.jsonl")
            try:
                sampler.snapshot([client])
                sampler.snapshot([client])
            finally:
                sampler.close()
                client.close(graceful=False)

            rows = [json.loads(line) for line in (
                root / "resources.jsonl").read_text(encoding="utf-8").splitlines()]
        self.assertEqual(2, len(rows))
        self.assertEqual("rtc-resource/v1", rows[-1]["schema_version"])
        self.assertGreater(rows[-1]["rss_bytes"], 0)
        self.assertGreater(rows[-1]["thread_count"], 0)
        self.assertEqual("host", rows[-1]["udp_counter_scope"])
        self.assertEqual(1, len(rows[-1]["client_sockets"]))
        self.assertGreater(rows[-1]["client_sockets"][0]["socket_rcvbuf_bytes"], 0)

    def test_report_summarizes_resource_and_receiver_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            client = module.HeadlessClient(
                0,
                {"account": "fixture", "password": "fixture"},
                "127.0.0.1",
                8080,
                8081,
                "resource-summary-fixture",
                root / "client-0",
                threading.Event(),
            )
            (root / "resources.jsonl").write_text(json.dumps({
                "cpu_percent": 12.5,
                "rss_bytes": 4096,
                "thread_count": 3,
                "open_file_descriptors": 9,
                "udp_rx_errors": 2,
                "udp_kernel_drops": None,
                "missing_fields": ["udp_kernel_drops"],
                "client_sockets": [{
                    "socket_rcvbuf_bytes": 65536,
                    "socket_sndbuf_bytes": 32768,
                    "recv_calls_delta": 20,
                    "recv_timeouts_delta": 2,
                    "recv_errors_delta": 1,
                    "invalid_packets_delta": 3,
                    "receiver_loop_max_gap_ms": 250.0,
                }],
            }) + "\n", encoding="utf-8")
            try:
                report = module.write_report(
                    root,
                    {"name": "fixture", "publishers": 0,
                     "stop_udp_receiver_index": 0},
                    [client],
                    1.0,
                    None,
                )
            finally:
                client.close(graceful=False)

        evidence = report["resource_evidence"]
        self.assertEqual(3, evidence["thread_count_max"])
        self.assertEqual(9, evidence["open_file_descriptors_max"])
        self.assertEqual(20, evidence["recv_calls_total"])
        self.assertEqual(1, evidence["recv_errors_total"])
        self.assertEqual(250.0, evidence["receiver_loop_max_gap_ms"])
        self.assertIsNone(evidence["udp_kernel_drops_total"])
        self.assertIn("udp_kernel_drops", evidence["missing_fields"])


if __name__ == "__main__":
    unittest.main()
