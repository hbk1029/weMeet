import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

from test.media_report import (
    first_nonzero_after,
    load_json,
    load_jsonl,
    longest_nonzero_run,
    metric_window_summary,
    validate_event_context,
    validate_operation_lifecycles,
)


def sample(timestamp: str, value: int) -> dict:
    return {
        "timestamp_utc": timestamp,
        "camera": {"rx_fps": value},
    }


class MediaReportTests(unittest.TestCase):
    def test_load_json_accepts_utf8_bom(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "snapshot.json"
            path.write_bytes(b"\xef\xbb\xbf{\"active\":\"active\"}\n")
            self.assertEqual("active", load_json(path)["active"])

    def test_longest_nonzero_run_resets_on_zero_and_time_gap(self) -> None:
        rows = [
            sample("2026-10-03T00:00:00Z", 1),
            sample("2026-10-03T00:00:01Z", 1),
            sample("2026-10-03T00:00:02Z", 0),
            sample("2026-10-03T00:00:03Z", 1),
            sample("2026-10-03T00:00:06Z", 1),
        ]
        self.assertEqual(longest_nonzero_run(rows, "camera.rx_fps"), 2)

    def test_first_nonzero_after_returns_earliest_delay(self) -> None:
        rows = [
            sample("2026-10-03T00:00:04Z", 1),
            sample("2026-10-03T00:00:02Z", 0),
            sample("2026-10-03T00:00:03Z", 1),
        ]
        start = datetime(2026, 10, 3, 0, 0, 2, tzinfo=timezone.utc)
        self.assertEqual(first_nonzero_after(rows, "camera.rx_fps", start), 1.0)

    def test_metric_window_summary_applies_grace_and_end_boundary(self) -> None:
        rows = [
            sample("2026-10-03T00:00:01Z", 9),
            sample("2026-10-03T00:00:02Z", 0),
            sample("2026-10-03T00:00:03Z", 0),
            sample("2026-10-03T00:00:04Z", 7),
        ]
        start = datetime(2026, 10, 3, 0, 0, 0, tzinfo=timezone.utc)
        end = datetime(2026, 10, 3, 0, 0, 4, tzinfo=timezone.utc)
        self.assertEqual(
            metric_window_summary(rows, "camera.rx_fps", start, end, grace_seconds=2.0),
            {"sample_count": 2, "zero_count": 2, "nonzero_count": 0},
        )

    def test_load_jsonl_reports_line_number(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "events.jsonl"
            path.write_text('{"event":"ok"}\nnot-json\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, r"events\.jsonl:2: invalid JSON"):
                load_jsonl(path)

    def test_validate_event_context_and_lifecycle(self) -> None:
        base = {
            "schema_version": "rtc-test/v1",
            "test_run_id": "run-1",
            "session_id": "host-session",
            "operation_id": "login-1",
            "room_id": None,
            "user_id": None,
            "ssrc": None,
            "stream_type": None,
            "direction": "process",
            "monotonic_timestamp_us": 10,
            "wall_timestamp_ms": 20,
            "result": "begin",
            "error_code": None,
            "role": "host",
            "process_id": 42,
            "app_version": "0.1.0",
            "git_commit": "abc",
            "protocol_version": 1,
        }
        begin = {**base, "event": "login_begin", "event_name": "login_begin"}
        success = {
            **base,
            "event": "login_success",
            "event_name": "login_success",
            "result": "success",
            "user_id": 1,
        }
        self.assertEqual(validate_event_context([begin, success], "run-1", "host"), [])
        self.assertEqual(validate_operation_lifecycles([begin, success]), [])

    def test_validate_operation_lifecycle_reports_missing_terminal(self) -> None:
        rows = [{"event_name": "join_begin", "operation_id": "join-1"}]
        issues = validate_operation_lifecycles(rows)
        self.assertEqual(issues[0]["issue"], "terminal_count")

    def test_validate_operation_lifecycle_reports_terminal_without_begin(self) -> None:
        rows = [{"event_name": "first_rtp_received", "operation_id": "subscribe-1"}]
        issues = validate_operation_lifecycles(rows)
        self.assertEqual(issues[0]["issue"], "terminal_without_begin")


if __name__ == "__main__":
    unittest.main()
