from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from test.report.build_report import build


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value) + "\n", encoding="utf-8")


def write_jsonl(path: Path, rows: list[dict[str, object]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        "".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8"
    )


class BuildReportTest(unittest.TestCase):
    def test_missing_one_role_resource_history_is_not_evaluated(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            run_dir = Path(temp_dir) / "run"
            write_json(run_dir / "report.json", {"result": "PASS", "checks": []})
            process_started = {
                "event_name": "process_started",
                "scenario": "rtc_baseline_10m",
            }
            write_jsonl(run_dir / "host" / "events.jsonl", [process_started])
            write_jsonl(run_dir / "guest" / "events.jsonl", [process_started])
            write_jsonl(
                run_dir / "host" / "resources.jsonl",
                [
                    {"timestamp_utc": "2026-01-01T00:00:00+00:00",
                     "cpu_percent": 1.0, "rss_bytes": 100},
                    {"timestamp_utc": "2026-01-01T00:10:00+00:00",
                     "cpu_percent": 1.0, "rss_bytes": 200},
                ],
            )
            write_jsonl(
                run_dir / "guest" / "resources.jsonl",
                [{"timestamp_utc": "2026-01-01T00:00:00+00:00",
                  "cpu_percent": 1.0, "rss_bytes": 100}],
            )

            summary = build(run_dir)
            gates = {gate["name"]: gate for gate in summary["gates"]}

            self.assertEqual(
                "NOT_EVALUATED", gates["client RSS growth (bytes)"]["status"]
            )
            self.assertEqual(
                "NOT_EVALUATED",
                gates["observed stable duration (seconds)"]["status"],
            )

    def test_sixty_minute_soak_uses_long_run_gates(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            run_dir = Path(temp_dir) / "run"
            write_json(run_dir / "report.json", {"result": "PASS", "checks": []})
            process_started = {
                "event_name": "process_started",
                "scenario": "rtc_soak_60m",
            }
            for role in ("host", "guest"):
                write_jsonl(run_dir / role / "events.jsonl", [process_started])
                write_jsonl(
                    run_dir / role / "resources.jsonl",
                    [
                        {"timestamp_utc": "2026-01-01T00:00:00+00:00",
                         "cpu_percent": 1.0, "rss_bytes": 100},
                        {"timestamp_utc": "2026-01-01T00:59:01+00:00",
                         "cpu_percent": 1.0, "rss_bytes": 200},
                    ],
                )

            summary = build(run_dir)
            gates = {gate["name"]: gate for gate in summary["gates"]}

            self.assertIn("network loss P95", gates)
            self.assertEqual(
                3540.0, gates["observed stable duration (seconds)"]["threshold"]
            )
            self.assertEqual(
                "PASS", gates["observed stable duration (seconds)"]["status"]
            )


if __name__ == "__main__":
    unittest.main()
