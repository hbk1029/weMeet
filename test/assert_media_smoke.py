#!/usr/bin/env python3
"""Assert a completed two-client WeMeet media smoke run and write reports."""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any

try:
    from .media_report import (
        first_nonzero_after,
        load_json,
        load_jsonl,
        longest_nonzero_run,
        metric_window_summary,
        parse_time,
        probe_recording,
        validate_event_context,
        validate_operation_lifecycles,
    )
    from .media_quality import analyze_stream
    from .analyzer.media_dump import build_summary as build_media_dump_summary
    from .analyzer.quality_report import build_quality_report
    from .analyzer.av_sync import analyze_av_sync
except ImportError:  # Direct script execution from test/run_media_smoke.ps1.
    from media_report import (
        first_nonzero_after,
        load_json,
        load_jsonl,
        longest_nonzero_run,
        metric_window_summary,
        parse_time,
        probe_recording,
        validate_event_context,
        validate_operation_lifecycles,
    )
    from media_quality import analyze_stream
    from analyzer.media_dump import build_summary as build_media_dump_summary
    from analyzer.quality_report import build_quality_report
    from analyzer.av_sync import analyze_av_sync


class Report:
    def __init__(self) -> None:
        self.checks: list[dict[str, Any]] = []

    def add(self, name: str, status: str, details: Any) -> None:
        self.checks.append({"name": name, "status": status, "details": details})

    @property
    def result(self) -> str:
        statuses = {check["status"] for check in self.checks}
        if "FAIL" in statuses:
            return "FAIL"
        if "SKIP" in statuses:
            return "SKIP"
        return "PASS"


def check_orchestration_error(report: Report, run_dir: Path) -> None:
    error_path = run_dir / "orchestration-error.txt"
    if not error_path.is_file():
        return
    error = error_path.read_text(encoding="utf-8-sig").strip()
    if error:
        report.add("orchestration", "FAIL", {"error": error})


def events_by_name(rows: list[dict[str, Any]]) -> dict[str, list[dict[str, Any]]]:
    result: dict[str, list[dict[str, Any]]] = {}
    for row in rows:
        result.setdefault(str(row.get("event", "")), []).append(row)
    return result


def check_required_events(
    report: Report, role: str, rows: list[dict[str, Any]], required: list[str]
) -> dict[str, list[dict[str, Any]]]:
    grouped = events_by_name(rows)
    missing = [name for name in required if name not in grouped]
    failures = grouped.get("test_failed", [])
    status = "PASS" if not missing and not failures else "FAIL"
    report.add(
        f"{role} events",
        status,
        {"missing": missing, "failures": failures, "event_count": len(rows)},
    )
    return grouped


def validate_missing_numeric_fields(rows: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Unknown numeric context is JSON null; zero must never impersonate a measurement."""
    issues: list[dict[str, Any]] = []
    for index, row in enumerate(rows, 1):
        for field in ("room_id", "user_id", "ssrc"):
            if row.get(field) == 0:
                issues.append({"line": index, "field": field, "issue": "zero_sentinel"})
    return issues


def check_reconnect_closure(
    report: Report,
    run_dir: Path,
    run_id: str,
    host_events: list[dict[str, Any]],
    guest_events: list[dict[str, Any]],
    meeting_id: Any,
) -> None:
    check_required_events(
        report,
        "host RTC-T1 closure",
        host_events,
        [
            "login_begin",
            "login_success",
            "join_begin",
            "join_success",
            "publish_begin",
            "first_rtp_sent",
            "reconnect_begin",
            "reconnect_success",
            "leave_begin",
            "leave_end",
        ],
    )
    check_required_events(
        report,
        "guest RTC-T1 closure",
        guest_events,
        [
            "login_begin",
            "login_success",
            "join_begin",
            "join_success",
            "subscribe_begin",
            "first_rtp_received",
            "leave_begin",
            "leave_end",
        ],
    )

    server_events = load_jsonl(run_dir / "server" / "events.jsonl")
    check_required_events(
        report,
        "server RTC-T1 closure",
        server_events,
        [
            "server_join_success",
            "server_rejoin_success",
            "server_stream_registered",
            "server_first_rtp_received",
            "server_first_rtp_forwarded",
            "server_meeting_ended",
        ],
    )
    server_context_issues = validate_event_context(server_events, run_id, "server")
    report.add(
        "server RTC event context",
        "PASS" if not server_context_issues else "FAIL",
        {"issues": server_context_issues, "event_count": len(server_events)},
    )

    missing_value_issues = []
    for role, rows in (
        ("host", host_events),
        ("guest", guest_events),
        ("server", server_events),
    ):
        for issue in validate_missing_numeric_fields(rows):
            missing_value_issues.append({"role": role, **issue})
    report.add(
        "missing numeric context remains null",
        "PASS" if not missing_value_issues else "FAIL",
        {"issues": missing_value_issues},
    )

    target_server_events = [row for row in server_events if row.get("room_id") == meeting_id]
    target_names = {str(row.get("event", "")) for row in target_server_events}
    expected_names = {
        "server_join_success",
        "server_rejoin_success",
        "server_stream_registered",
        "server_first_rtp_received",
        "server_first_rtp_forwarded",
        "server_meeting_ended",
    }
    room_linked = bool(meeting_id) and expected_names.issubset(target_names)
    report.add(
        "client/server room association",
        "PASS" if room_linked else "FAIL",
        {
            "meeting_id": meeting_id,
            "server_event_names": sorted(target_names),
            "missing": sorted(expected_names - target_names),
        },
    )


def media_check(
    report: Report,
    name: str,
    sender_rows: list[dict[str, Any]],
    sender_metric: str,
    receiver_rows: list[dict[str, Any]],
    receiver_metric: str,
    minimum: int,
) -> None:
    sender_run = longest_nonzero_run(sender_rows, sender_metric)
    receiver_run = longest_nonzero_run(receiver_rows, receiver_metric)
    if sender_run == 0:
        status = "SKIP"
        reason = "sender produced no data; hardware may be unavailable or busy"
    elif sender_run < minimum or receiver_run < minimum:
        status = "FAIL"
        reason = "nonzero windows did not meet the threshold"
    else:
        status = "PASS"
        reason = "sender and receiver both sustained media"
    report.add(
        name,
        status,
        {
            "sender_metric": sender_metric,
            "sender_longest_run": sender_run,
            "receiver_metric": receiver_metric,
            "receiver_longest_run": receiver_run,
            "required_run": minimum,
            "reason": reason,
        },
    )


def check_audio_mute_restart(
    report: Report,
    host_events: dict[str, list[dict[str, Any]]],
    host_stats: list[dict[str, Any]],
    guest_stats: list[dict[str, Any]],
) -> None:
    audio_on = host_events.get("audio_on", [])
    audio_off = host_events.get("audio_off", [])
    if longest_nonzero_run(host_stats, "audio.tx_pkts") == 0:
        report.add(
            "audio mute and restart",
            "SKIP",
            {"reason": "sender produced no audio; hardware may be unavailable"},
        )
        return
    if len(audio_on) < 2 or len(audio_off) < 2:
        report.add(
            "audio mute and restart",
            "FAIL",
            {
                "reason": "expected mute, restart and final stop events",
                "audio_on_events": len(audio_on),
                "audio_off_events": len(audio_off),
            },
        )
        return

    mute_time = parse_time(str(audio_off[0]["timestamp_utc"]))
    restart_time = parse_time(str(audio_on[1]["timestamp_utc"]))
    sender_silence = metric_window_summary(
        host_stats, "audio.tx_pkts", mute_time, restart_time, grace_seconds=1.0
    )
    # Receiver stats are trailing one-second buckets.  The first bucket after
    # the sender mute can still contain packets captured before the mute plus
    # packets already in the UDP/playback path, so require one full additional
    # bucket before asserting silence.
    receiver_grace_seconds = 2.0
    receiver_silence = metric_window_summary(
        guest_stats, "audio.rx_pkts", mute_time, restart_time,
        grace_seconds=receiver_grace_seconds
    )
    sender_recovery = first_nonzero_after(host_stats, "audio.tx_pkts", restart_time)
    receiver_recovery = first_nonzero_after(guest_stats, "audio.rx_pkts", restart_time)
    passed = (
        sender_silence["sample_count"] >= 2
        and sender_silence["nonzero_count"] == 0
        and receiver_silence["sample_count"] >= 2
        and receiver_silence["nonzero_count"] == 0
        and sender_recovery is not None
        and sender_recovery <= 5.0
        and receiver_recovery is not None
        and receiver_recovery <= 5.0
    )
    report.add(
        "audio mute and restart",
        "PASS" if passed else "FAIL",
        {
            "mute_window_seconds": (restart_time - mute_time).total_seconds(),
            "sender_grace_seconds": 1.0,
            "receiver_grace_seconds": receiver_grace_seconds,
            "sender_silence": sender_silence,
            "receiver_silence": receiver_silence,
            "sender_recovery_seconds": sender_recovery,
            "receiver_recovery_seconds": receiver_recovery,
            "recovery_limit_seconds": 5.0,
        },
    )


def scan_logs(report: Report, run_dir: Path) -> None:
    critical_patterns = re.compile(
        r"assertion failed|access violation|segmentation fault|stack overflow|"
        r"avcodec[^\r\n]*failed|fatal error|"
        r"non monotonically increasing|backward in time|interleaved_write",
        re.IGNORECASE,
    )
    hardware_patterns = re.compile(
        r"open(?:ing)?[^\r\n]*camera[^\r\n]*failed|camera[^\r\n]*(?:unavailable|busy)|"
        r"SDL_OpenAudioDevice[^\r\n]*failed|no audio capture device",
        re.IGNORECASE,
    )
    critical_hits: list[dict[str, str]] = []
    hardware_hits: list[dict[str, str]] = []
    for path in sorted(run_dir.glob("*/*")):
        if path.name not in {"stdout.log", "stderr.log", "trace.log"} or not path.is_file():
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in critical_patterns.finditer(text):
            critical_hits.append({"file": str(path.relative_to(run_dir)), "match": match.group(0)})
        for match in hardware_patterns.finditer(text):
            hardware_hits.append({"file": str(path.relative_to(run_dir)), "match": match.group(0)})
    status = "FAIL" if critical_hits else ("SKIP" if hardware_hits else "PASS")
    report.add(
        "client crash/error log scan",
        status,
        {"critical_hits": critical_hits, "hardware_unavailable": hardware_hits},
    )


def server_check(report: Report, before_path: Path, after_path: Path) -> None:
    before = load_json(before_path)
    after = load_json(after_path)
    stable = (
        int(before.get("pid", 0)) > 0
        and before.get("pid") == after.get("pid")
        and before.get("nrestarts") == after.get("nrestarts")
        and after.get("active") == "active"
        and after.get("sub") == "running"
        and bool(after.get("tcp_listening"))
        and bool(after.get("udp_listening"))
    )
    report.add("server stability", "PASS" if stable else "FAIL", {"before": before, "after": after})


def write_reports(report: Report, run_dir: Path) -> None:
    payload = {"result": report.result, "checks": report.checks}
    (run_dir / "report.json").write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    lines = [f"# WeMeet media smoke: {report.result}", "", "| Check | Status | Details |", "|---|---|---|"]
    for check in report.checks:
        details = json.dumps(check["details"], ensure_ascii=False, separators=(",", ":"))
        lines.append(f"| {check['name']} | {check['status']} | `{details.replace('|', '&#124;')}` |")
    (run_dir / "report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--ffprobe", type=Path, required=True)
    parser.add_argument("--server-before", type=Path, required=True)
    parser.add_argument("--server-after", type=Path, required=True)
    parser.add_argument("--expected-scenario", required=True)
    parser.add_argument("--host-exit", type=int, required=True)
    parser.add_argument("--guest-exit", type=int, required=True)
    args = parser.parse_args()

    report = Report()
    check_orchestration_error(report, args.run_dir)
    try:
        host_events = load_jsonl(args.run_dir / "host" / "events.jsonl")
        guest_events = load_jsonl(args.run_dir / "guest" / "events.jsonl")
        host_stats = load_jsonl(args.run_dir / "host" / "stats.jsonl")
        guest_stats = load_jsonl(args.run_dir / "guest" / "stats.jsonl")

        reconnect_scenario = args.expected_scenario == "synthetic_reconnect"
        long_scenario = args.expected_scenario in {
            "rtc_baseline_10m", "rtc_soak_30m", "rtc_soak_60m"
        }
        scenario_path = Path(__file__).parent / "scenarios" / f"{args.expected_scenario}.json"
        scenario_config = (
            json.loads(scenario_path.read_text(encoding="utf-8"))
            if scenario_path.is_file()
            else {}
        )
        thresholds = scenario_config.get("thresholds", {})
        host_required = [
            "login_ok",
            "meeting_created",
            "member_ready",
            "audio_on",
            "camera_on",
            "screen_on",
            "scenario_complete",
        ]
        if not reconnect_scenario:
            host_required.extend(["recording_started", "recording_stopped"])
        host = check_required_events(
            report,
            "host",
            host_events,
            host_required,
        )
        guest = check_required_events(
            report,
            "guest",
            guest_events,
            ["login_ok", "meeting_joined", "member_ready", "meeting_ended", "scenario_complete"],
        )

        expected_run_id = args.run_dir.name
        for role, rows in (("host", host_events), ("guest", guest_events)):
            context_issues = validate_event_context(rows, expected_run_id, role)
            report.add(
                f"{role} RTC event context",
                "PASS" if not context_issues else "FAIL",
                {"issues": context_issues},
            )
            lifecycle_issues = validate_operation_lifecycles(rows)
            report.add(
                f"{role} RTC operation lifecycle",
                "PASS" if not lifecycle_issues else "FAIL",
                {"issues": lifecycle_issues},
            )

        host_scenario = host.get("process_started", [{}])[0].get("scenario")
        guest_scenario = guest.get("process_started", [{}])[0].get("scenario")
        scenario_ok = host_scenario == args.expected_scenario and guest_scenario == args.expected_scenario
        report.add(
            "scenario identity",
            "PASS" if scenario_ok else "FAIL",
            {"expected": args.expected_scenario, "host": host_scenario, "guest": guest_scenario},
        )

        host_meeting = host.get("meeting_created", [{}])[0].get("meeting_id")
        guest_meeting = guest.get("meeting_joined", [{}])[0].get("meeting_id")
        report.add(
            "meeting identity",
            "PASS" if host_meeting and host_meeting == guest_meeting else "FAIL",
            {"host": host_meeting, "guest": guest_meeting},
        )
        if reconnect_scenario:
            check_reconnect_closure(
                report,
                args.run_dir,
                expected_run_id,
                host_events,
                guest_events,
                host_meeting,
            )
        host_participants = host.get("member_ready", [{}])[0].get("participant_count")
        guest_participants = guest.get("member_ready", [{}])[0].get("participant_count")
        report.add(
            "participant count",
            "PASS" if host_participants == 2 and guest_participants == 2 else "FAIL",
            {"host": host_participants, "guest": guest_participants, "required": 2},
        )
        exits_ok = args.host_exit == 0 and args.guest_exit == 0
        report.add(
            "client exit codes",
            "PASS" if exits_ok else "FAIL",
            {"host": args.host_exit, "guest": args.guest_exit},
        )

        sustained_windows = int(thresholds.get("consecutive_nonzero_windows", 3))
        media_check(report, "audio RTP path", host_stats, "audio.tx_pkts", guest_stats, "audio.rx_pkts", sustained_windows)
        camera_sender_run = longest_nonzero_run(host_stats, "camera.tx_fps")
        media_check(report, "camera RTP path", host_stats, "camera.tx_fps", guest_stats, "camera.rx_fps", sustained_windows)
        media_check(report, "screen RTP path", host_stats, "screen.tx_fps", guest_stats, "screen.rx_fps", sustained_windows)

        quality_scenario = args.expected_scenario in {"synthetic_baseline", "media_baseline"}
        if quality_scenario:
            dump_summary = build_media_dump_summary(
                args.run_dir / "host", args.run_dir / "guest"
            )
            (args.run_dir / "media-dump-summary.json").write_text(
                json.dumps(dump_summary, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            dump_details = {
                "schema_version": dump_summary["schema_version"],
                "status": dump_summary["status"],
                "reference_frames": {
                    stream: dump_summary["reference"][stream].get("frame_count")
                    for stream in ("audio", "camera", "screen")
                },
                "receiver_frames": {
                    stream: dump_summary["receiver"][stream].get("frame_count")
                    for stream in ("audio", "camera", "screen")
                },
            }
            report.add(
                "standard media sender/receiver evidence",
                "PASS" if dump_summary["status"] == "complete" else "FAIL",
                dump_details,
            )
            quality_v1 = build_quality_report(
                args.run_dir / "host", args.run_dir / "guest"
            )
            (args.run_dir / "objective-quality-v1.json").write_text(
                json.dumps(quality_v1, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )
            audio_quality = quality_v1["metrics"]["audio"]
            report.add(
                "audio objective quality",
                "PASS"
                if audio_quality.get("status") == "evaluated"
                and audio_quality.get("pass")
                else "FAIL",
                audio_quality,
            )
            if args.expected_scenario == "synthetic_baseline":
                sync_thresholds = scenario_config.get("av_sync_thresholds", {})
                av_sync = analyze_av_sync(
                    args.run_dir / "guest",
                    minimum_cues=int(sync_thresholds.get("minimum_cues", 5)),
                    lower_bound_ms=float(sync_thresholds.get("minimum_ms", -125.0)),
                    upper_bound_ms=float(sync_thresholds.get("maximum_ms", 45.0)),
                )
                (args.run_dir / "av-sync-v1.json").write_text(
                    json.dumps(av_sync, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8",
                )
                report.add(
                    "receiver presentation A/V sync",
                    "PASS"
                    if av_sync.get("status") == "evaluated" and av_sync.get("pass")
                    else "FAIL",
                    av_sync,
                )
            quality_thresholds = scenario_config.get("quality_thresholds", {})
            quality_payload: dict[str, Any] = {}
            for stream in ("camera", "screen"):
                stream_thresholds = quality_thresholds.get(stream, {})
                quality = analyze_stream(
                    args.run_dir / "host",
                    args.run_dir / "guest",
                    stream,
                    min_fps=float(stream_thresholds.get("min_fps", 20.0)),
                    max_p95_ms=float(stream_thresholds.get("max_p95_ms", 120.0)),
                    max_gap_ms=float(stream_thresholds.get("max_gap_ms", 500.0)),
                    source_min_fps=float(stream_thresholds.get(
                        "source_min_fps", stream_thresholds.get("min_fps", 20.0)
                    )),
                    source_max_p95_ms=float(stream_thresholds.get(
                        "source_max_p95_ms", stream_thresholds.get("max_p95_ms", 120.0)
                    )),
                    source_max_gap_ms=float(stream_thresholds.get(
                        "source_max_gap_ms", stream_thresholds.get("max_gap_ms", 500.0)
                    )),
                )
                quality_payload[stream] = quality
                if quality.get("status") != "evaluated":
                    # Both deterministic and physical Hardware baselines are
                    # hard gates. Missing reference/receiver evidence must not
                    # silently turn a real-device cadence check into PASS.
                    report.add(f"{stream} objective clarity", "FAIL", quality)
                    report.add(f"{stream} objective smoothness", "FAIL", quality)
                    continue
                clarity = quality["clarity"]
                smoothness = quality["smoothness"]
                report.add(
                    f"{stream} objective clarity",
                    "PASS" if clarity["pass"] else "FAIL",
                    clarity,
                )
                report.add(
                    f"{stream} objective smoothness",
                    "PASS" if smoothness["pass"] else "FAIL",
                    smoothness,
                )
            (args.run_dir / "objective-quality.json").write_text(
                json.dumps(quality_payload, ensure_ascii=False, indent=2) + "\n",
                encoding="utf-8",
            )

        if reconnect_scenario:
            reconnect_events = host.get("reconnect_success", [])
            recoveries: dict[str, float | None] = {}
            if reconnect_events:
                reconnect_time = parse_time(str(reconnect_events[-1]["timestamp_utc"]))
                for metric in ("audio.rx_pkts", "camera.rx_fps", "screen.rx_fps"):
                    recoveries[metric] = first_nonzero_after(guest_stats, metric, reconnect_time)
            recovered = bool(reconnect_events) and all(
                value is not None and value <= 5.0 for value in recoveries.values()
            )
            report.add(
                "media recovery after reconnect",
                "PASS" if recovered else "FAIL",
                {"recovery_seconds": recoveries, "limit_seconds": 5.0},
            )
        elif not long_scenario:
            check_audio_mute_restart(report, host, host_stats, guest_stats)

        camera_events = host.get("camera_on", [])
        if reconnect_scenario:
            pass
        elif long_scenario:
            pass
        elif camera_sender_run == 0:
            report.add(
                "camera restart recovery",
                "SKIP",
                {"reason": "camera produced no frames; hardware may be unavailable or busy"},
            )
        elif len(camera_events) >= 2:
            restart_time = parse_time(str(camera_events[1]["timestamp_utc"]))
            recovery = first_nonzero_after(guest_stats, "camera.rx_fps", restart_time)
            recovered = recovery is not None and recovery <= 5.0
            report.add(
                "camera restart recovery",
                "PASS" if recovered else "FAIL",
                {"recovery_seconds": recovery, "limit_seconds": 5.0},
            )
        else:
            report.add("camera restart recovery", "FAIL", {"reason": "second camera_on event missing"})

        recording = args.run_dir / "host" / "recording.mp4"
        if reconnect_scenario:
            pass
        elif not recording.exists():
            report.add("recording container", "FAIL", {"reason": "recording.mp4 missing"})
        else:
            try:
                probe = probe_recording(args.ffprobe, recording)
                streams = probe.get("streams", [])
                codecs = {(stream.get("codec_type"), stream.get("codec_name")) for stream in streams}
                duration = float(probe.get("format", {}).get("duration", 0))
                size = int(probe.get("format", {}).get("size", recording.stat().st_size))
                min_duration = float(thresholds.get("recording_min_duration_seconds", 10.0))
                min_bytes = int(thresholds.get("recording_min_bytes", 102400))
                valid = (
                    ("video", "h264") in codecs
                    and ("audio", "aac") in codecs
                    and duration >= min_duration
                    and size >= min_bytes
                )
                report.add(
                    "recording container",
                    "PASS" if valid else "FAIL",
                    {"duration_seconds": duration, "size_bytes": size,
                     "minimum_duration_seconds": min_duration, "minimum_bytes": min_bytes,
                     "codecs": sorted(map(list, codecs))},
                )
            except Exception as exc:  # keep all evidence in the report
                report.add("recording container", "FAIL", {"error": str(exc)})

        scan_logs(report, args.run_dir)
        server_check(report, args.server_before, args.server_after)
    except Exception as exc:
        report.add("artifact parsing", "FAIL", {"error": str(exc)})

    write_reports(report, args.run_dir)
    print(f"MEDIA_SMOKE={report.result}")
    print(args.run_dir / "report.md")
    return {"PASS": 0, "FAIL": 1, "SKIP": 2}[report.result]


if __name__ == "__main__":
    sys.exit(main())
