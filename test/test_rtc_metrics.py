from __future__ import annotations

import unittest

from test.rtc_metrics import (
    aggregate_first_frame, aggregate_qos, aggregate_stalls, distribution,
    nearest_rank,
)


class RtcMetricsTest(unittest.TestCase):
    def test_nearest_rank(self) -> None:
        self.assertEqual(nearest_rank([1, 2, 3, 4], 0.95), 4)
        self.assertIsNone(nearest_rank([], 0.95))

    def test_missing_never_becomes_zero(self) -> None:
        self.assertEqual(distribution([])["status"], "missing")
        qos = aggregate_qos([{"rtt_ms": None, "jitter_ms": 0.0}])
        self.assertIsNone(qos["fields"]["rtt_ms"]["p95"])
        self.assertEqual(qos["fields"]["jitter_ms"]["p95"], 0.0)

    def test_first_frame_uses_operation_id(self) -> None:
        rows = [
            {"event_name": "subscribe_begin", "operation_id": "s1", "elapsed_ms": 10,
             "stream_type": "camera_high"},
            {"event_name": "first_rtp_received", "operation_id": "s1", "elapsed_ms": 20},
            {"event_name": "first_frame_decoded", "operation_id": "s1", "elapsed_ms": 30},
            {"event_name": "first_frame_rendered", "operation_id": "s1", "elapsed_ms": 40},
        ]
        result = aggregate_first_frame(rows)
        self.assertEqual(result["subscribe_first_rtp_success_rate"], 1.0)
        self.assertEqual(result["first_render_ms"]["p95"], 30.0)
        self.assertEqual(result["first_rtp_to_decode_ms"]["p95"], 10.0)
        self.assertEqual(result["first_rtp_to_render_ms"]["p95"], 20.0)
        self.assertEqual(
            result["first_rtp_to_render_by_media"]["camera"]["p95"], 20.0
        )
        self.assertIsNone(
            result["first_rtp_to_render_by_media"]["audio"]["p95"]
        )

    def test_first_rtp_pipeline_stays_missing_without_stage(self) -> None:
        rows = [
            {"event_name": "subscribe_begin", "operation_id": "s1", "elapsed_ms": 10},
            {"event_name": "first_rtp_received", "operation_id": "s1", "elapsed_ms": 20},
        ]
        result = aggregate_first_frame(rows)
        self.assertEqual(result["first_rtp_to_render_ms"]["status"], "missing")
        self.assertIsNone(result["first_rtp_to_render_ms"]["p95"])

    def test_stall_stage_is_separate(self) -> None:
        rows = [
            {"event_name": "stall_end", "stream_type": "camera_low",
             "stall_stage": "decode", "duration_ms": 100},
            {"event_name": "stall_end", "stream_type": "camera_low",
             "stall_stage": "render", "duration_ms": 200},
        ]
        result = aggregate_stalls(rows)
        self.assertEqual(result["groups"]["camera_low:decode"]["max"], 100.0)
        self.assertEqual(result["groups"]["camera_low:render"]["max"], 200.0)


if __name__ == "__main__":
    unittest.main()
