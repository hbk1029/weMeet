import unittest
from datetime import datetime, timedelta, timezone

from test.assert_media_smoke import Report, check_audio_mute_restart


class AudioMuteReportTests(unittest.TestCase):
    def setUp(self) -> None:
        self.base = datetime(2026, 10, 5, tzinfo=timezone.utc)
        self.events = {
            "audio_on": [
                {"timestamp_utc": self.timestamp(0)},
                {"timestamp_utc": self.timestamp(10)},
            ],
            "audio_off": [
                {"timestamp_utc": self.timestamp(6)},
                {"timestamp_utc": self.timestamp(20)},
            ],
        }

    def timestamp(self, seconds: int) -> str:
        return (self.base + timedelta(seconds=seconds)).isoformat().replace("+00:00", "Z")

    def stats(self, metric: str, leak_during_mute: bool = False) -> list[dict]:
        rows = []
        for second in range(1, 20):
            muted = 6 <= second < 10
            value = 50 if not muted or leak_during_mute else 0
            rows.append(
                {
                    "timestamp_utc": self.timestamp(second),
                    "audio": {metric: value},
                }
            )
        return rows

    def test_audio_mute_and_restart_passes_for_zero_window_and_recovery(self) -> None:
        report = Report()
        check_audio_mute_restart(
            report,
            self.events,
            self.stats("tx_pkts"),
            self.stats("rx_pkts"),
        )
        self.assertEqual("PASS", report.result)
        self.assertEqual(2, report.checks[0]["details"]["receiver_silence"]["zero_count"])
        self.assertEqual(2.0, report.checks[0]["details"]["receiver_grace_seconds"])

    def test_audio_mute_and_restart_fails_when_receiver_keeps_getting_packets(self) -> None:
        report = Report()
        check_audio_mute_restart(
            report,
            self.events,
            self.stats("tx_pkts"),
            self.stats("rx_pkts", leak_during_mute=True),
        )
        self.assertEqual("FAIL", report.result)
        self.assertGreater(
            report.checks[0]["details"]["receiver_silence"]["nonzero_count"], 0
        )


if __name__ == "__main__":
    unittest.main()
