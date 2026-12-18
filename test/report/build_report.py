"""Build a self-contained RTC release report from one media-smoke run."""

from __future__ import annotations

import argparse
import csv
import html
import json
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from test.rtc_metrics import (  # noqa: E402
    aggregate_first_frame, aggregate_qos, aggregate_resources,
    aggregate_stalls, load_jsonl,
)


def load_json(path: Path) -> dict[str, Any]:
    if not path.is_file():
        return {}
    return json.loads(path.read_text(encoding="utf-8-sig"))


def add_gate(gates: list[dict[str, Any]], name: str, value: float | None,
             limit: float, comparison: str = "max") -> None:
    if value is None:
        status = "NOT_EVALUATED"
    elif comparison == "min":
        status = "PASS" if value >= limit else "FAIL"
    else:
        status = "PASS" if value <= limit else "FAIL"
    gates.append({"name": name, "status": status, "value": value,
                  "comparison": comparison, "threshold": limit})


def flatten_metrics(metrics: dict[str, Any]) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    for role, role_metrics in metrics["roles"].items():
        for group_name in ("first_frame", "qos", "stalls", "resources"):
            group = role_metrics[group_name]
            if group_name == "qos":
                group = group["fields"]
            for metric, value in group.items():
                if (group_name == "first_frame"
                        and metric == "first_rtp_to_render_by_media"):
                    for media_type, media_value in value.items():
                        for statistic in ("sample_count", "mean", "p50", "p90",
                                          "p95", "p99", "max"):
                            rows.append({
                                "role": role,
                                "group": group_name,
                                "metric": f"first_rtp_to_render_ms.{media_type}",
                                "statistic": statistic,
                                "value": media_value[statistic],
                                "status": media_value["status"],
                            })
                    continue
                if isinstance(value, dict) and "status" in value:
                    for statistic in ("sample_count", "mean", "p50", "p90", "p95", "p99", "max"):
                        if statistic in value:
                            rows.append({"role": role, "group": group_name,
                                         "metric": metric, "statistic": statistic,
                                         "value": value[statistic], "status": value["status"]})
                elif isinstance(value, (int, float)) or value is None:
                    rows.append({"role": role, "group": group_name,
                                 "metric": metric, "statistic": "value",
                                 "value": value,
                                 "status": "observed" if value is not None else "missing"})
    av_sync = metrics.get("av_sync", {})
    offsets = av_sync.get("av_sync_offset_ms", {})
    for statistic in ("p50", "p95", "min", "max"):
        value = offsets.get(statistic)
        rows.append({
            "role": "guest", "group": "av_sync",
            "metric": "presentation_av_sync_offset_ms",
            "statistic": statistic, "value": value,
            "status": av_sync.get("status", "missing") if value is not None else "missing",
        })
    return rows


def write_html(path: Path, summary: dict[str, Any], base_report: dict[str, Any],
               bad_cases: list[dict[str, Any]]) -> None:
    gate_rows = "".join(
        "<tr><td>{}</td><td class='{}'>{}</td><td>{}</td><td>{} {}</td></tr>".format(
            html.escape(str(gate["name"])), gate["status"].lower().replace("_", "-"),
            gate["status"], html.escape(str(gate["value"])),
            "≥" if gate["comparison"] == "min" else "≤", gate["threshold"])
        for gate in summary["gates"]
    ) or "<tr><td colspan='4'>No scenario-specific release gates.</td></tr>"
    check_rows = "".join(
        "<tr><td>{}</td><td class='{}'>{}</td><td><code>{}</code></td></tr>".format(
            html.escape(str(check.get("name"))), str(check.get("status", "")).lower(),
            html.escape(str(check.get("status"))),
            html.escape(json.dumps(check.get("details", {}), ensure_ascii=False)))
        for check in base_report.get("checks", [])
    )
    bad_json = html.escape(json.dumps(bad_cases[:100], ensure_ascii=False, indent=2))
    metrics_json = html.escape(json.dumps(summary["metrics"], ensure_ascii=False, indent=2))
    document = f"""<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8"><title>WeMeet RTC report</title>
<style>body{{font-family:Segoe UI,Microsoft YaHei,sans-serif;margin:24px;color:#202124}}
table{{border-collapse:collapse;width:100%;margin:12px 0 24px}}th,td{{border:1px solid #ddd;padding:7px;text-align:left}}
th{{background:#f5f7fa}}.pass{{color:#137333;font-weight:700}}.fail{{color:#b3261e;font-weight:700}}
.not-evaluated,.skip{{color:#8a5a00;font-weight:700}}pre{{white-space:pre-wrap;background:#f7f7f7;padding:12px;max-height:520px;overflow:auto}}
</style></head><body><h1>WeMeet RTC 自动验收</h1>
<p>Run: <code>{html.escape(str(summary['test_run_id']))}</code> · Scenario: <code>{html.escape(str(summary['scenario']))}</code></p>
<h2 class="{summary['result'].lower().replace('_', '-')}">Result: {summary['result']}</h2>
<h3>Release gates</h3><table><tr><th>Gate</th><th>Status</th><th>Value</th><th>Threshold</th></tr>{gate_rows}</table>
<h3>Existing media checks</h3><table><tr><th>Check</th><th>Status</th><th>Details</th></tr>{check_rows}</table>
<h3>Bad cases</h3><pre>{bad_json}</pre><h3>Aggregated metrics</h3><pre>{metrics_json}</pre>
</body></html>"""
    path.write_text(document, encoding="utf-8")


def build(run_dir: Path) -> dict[str, Any]:
    base_report = load_json(run_dir / "report.json")
    scenario_name = "unknown"
    host_events = load_jsonl(run_dir / "host" / "events.jsonl")
    guest_events = load_jsonl(run_dir / "guest" / "events.jsonl")
    for row in host_events + guest_events:
        if row.get("event_name", row.get("event")) == "process_started":
            scenario_name = str(row.get("scenario", scenario_name))
            break
    scenario = load_json(REPO_ROOT / "test" / "scenarios" / f"{scenario_name}.json")
    thresholds = scenario.get("thresholds", {})

    roles: dict[str, Any] = {}
    combined_events: list[dict[str, Any]] = []
    combined_qos: list[dict[str, Any]] = []
    combined_resources: list[dict[str, Any]] = []
    for role, events in (("host", host_events), ("guest", guest_events)):
        qos = load_jsonl(run_dir / role / "qos.jsonl")
        resources = load_jsonl(run_dir / role / "resources.jsonl")
        roles[role] = {
            "first_frame": aggregate_first_frame(events),
            "qos": aggregate_qos(qos),
            "stalls": aggregate_stalls(events),
            "resources": aggregate_resources(resources),
        }
        combined_events.extend(events)
        combined_qos.extend(qos)
        combined_resources.extend(resources)

    combined_first = aggregate_first_frame(combined_events)
    combined_qos_metrics = aggregate_qos(combined_qos)
    combined_stalls = aggregate_stalls(combined_events)
    combined_resource_metrics = aggregate_resources(combined_resources)
    av_sync = load_json(run_dir / "av-sync-v1.json")
    metrics = {"roles": roles, "combined": {
        "first_frame": combined_first, "qos": combined_qos_metrics,
        "stalls": combined_stalls, "resources": combined_resource_metrics,
    }, "av_sync": av_sync}

    gates: list[dict[str, Any]] = []
    sync_thresholds = scenario.get("av_sync_thresholds", {})
    if sync_thresholds:
        offsets = av_sync.get("av_sync_offset_ms", {})
        add_gate(
            gates, "A/V sync maximum relative-delay offset (ms)",
            offsets.get("max"), float(sync_thresholds["maximum_ms"]),
        )
        add_gate(
            gates, "A/V sync minimum relative-delay offset (ms)",
            offsets.get("min"), float(sync_thresholds["minimum_ms"]), "min",
        )
    if scenario_name in {"rtc_baseline_10m", "rtc_soak_30m", "rtc_soak_60m"}:
        # SSRCs are registered when a member joins, before the scenario turns
        # each source on.  Subscribe-to-render therefore includes intentional
        # scenario delay.  The active pipeline gate starts at first RTP while
        # the original subscribe distributions remain visible in the report.
        pipeline_limit = thresholds.get(
            "first_rtp_to_render_p95_ms",
            thresholds.get("subscribe_first_render_p95_ms"),
        )
        if pipeline_limit is not None:
            for media_type in ("audio", "camera", "screen"):
                add_gate(
                    gates,
                    f"{media_type} first RTP to first render P95 (ms)",
                    combined_first["first_rtp_to_render_by_media"][media_type]["p95"],
                    float(pipeline_limit),
                )
        for field, key, label in (
            ("network_packet_loss_rate", "network_loss_p95", "network loss P95"),
            ("rtt_ms", "rtt_p95_ms", "RTT P95 (ms)"),
            ("jitter_ms", "jitter_p95_ms", "jitter P95 (ms)"),
        ):
            add_gate(gates, label, combined_qos_metrics["fields"][field]["p95"],
                     float(thresholds[key]))
        stall_max = combined_stalls["duration_ms"]["max"]
        if stall_max is None and combined_qos_metrics["snapshot_count"] > 0:
            stall_max = 0.0
        add_gate(gates, "maximum stall beyond tolerance (ms)", stall_max,
                 float(thresholds["max_stall_ms"]))
        add_gate(gates, "client CPU maximum (%)",
                 combined_resource_metrics["cpu_percent"]["max"],
                 float(thresholds["max_client_cpu_percent"]))
        rss_growth_values = [
            roles[role]["resources"]["rss_growth_bytes"] for role in roles
        ]
        rss_growth = (max(rss_growth_values)
                      if rss_growth_values
                      and all(value is not None for value in rss_growth_values)
                      else None)
        add_gate(gates, "client RSS growth (bytes)", rss_growth,
                 float(thresholds["max_client_rss_growth_bytes"]))
        duration_values = [
            roles[role]["resources"]["duration_seconds"] for role in roles
        ]
        duration = (min(duration_values)
                    if duration_values
                    and all(value is not None for value in duration_values)
                    else None)
        add_gate(
            gates,
            "observed stable duration (seconds)",
            duration,
            float(thresholds.get("stable_min_duration_seconds", 570.0)),
            "min",
        )

    base_result = str(base_report.get("result", "FAIL"))
    if base_result == "FAIL" or any(gate["status"] == "FAIL" for gate in gates):
        result = "FAIL"
    elif any(gate["status"] == "NOT_EVALUATED" for gate in gates):
        result = "NOT_EVALUATED"
    else:
        result = base_result if base_result in {"PASS", "SKIP"} else "PASS"

    bad_cases: list[dict[str, Any]] = []
    max_stall = float(thresholds.get("max_stall_ms", 2000))
    bad_cases.extend({"type": "stall", **case} for case in combined_stalls["bad_cases"]
                     if case["duration_ms"] > max_stall)
    qos_bad_cases: list[dict[str, Any]] = []
    for row in combined_qos:
        for field, threshold_key in (("network_packet_loss_rate", "network_loss_p95"),
                                     ("rtt_ms", "rtt_p95_ms"),
                                     ("jitter_ms", "jitter_p95_ms")):
            value = row.get(field)
            limit = thresholds.get(threshold_key)
            if isinstance(value, (int, float)) and limit is not None and value > float(limit):
                qos_bad_cases.append({"type": "qos_threshold", "field": field,
                                      "value": value, "threshold": limit,
                                      "role": row.get("role"), "ssrc": row.get("ssrc"),
                                      "stream_type": row.get("stream_type"),
                                      "timestamp_utc": row.get("timestamp_utc")})
    # Raw JSONL remains the complete source of truth.  Keep only the worst
    # repeated QoS examples in the human-facing bad-case bundle so a long run
    # cannot create an unbounded report containing thousands of near-identical
    # one-second snapshots.
    qos_bad_cases.sort(
        key=lambda case: float(case["value"]) / max(float(case["threshold"]), 1e-12),
        reverse=True,
    )
    bad_cases.extend(qos_bad_cases[:200])
    bad_cases.extend({"type": "media_check", **check}
                     for check in base_report.get("checks", [])
                     if check.get("status") == "FAIL")

    summary = {
        "schema_version": "rtc-summary/v1", "test_run_id": run_dir.name,
        "scenario": scenario_name, "result": result, "base_result": base_result,
        "gates": gates, "missing_required_metrics": [
            gate["name"] for gate in gates if gate["status"] == "NOT_EVALUATED"],
        "bad_case_counts": {
            "qos_threshold_total": len(qos_bad_cases),
            "qos_threshold_included": min(len(qos_bad_cases), 200),
        },
        "metrics": metrics,
    }
    (run_dir / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (run_dir / "bad-cases.json").write_text(
        json.dumps(bad_cases, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    with (run_dir / "metrics.csv").open("w", encoding="utf-8-sig", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=(
            "role", "group", "metric", "statistic", "value", "status"))
        writer.writeheader()
        writer.writerows(flatten_metrics(metrics))
    write_html(run_dir / "report.html", summary, base_report, bad_cases)
    return summary


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-dir", type=Path, required=True)
    args = parser.parse_args()
    summary = build(args.run_dir)
    print(f"RTC_REPORT={summary['result']}")
    print(args.run_dir / "report.html")
    return {"PASS": 0, "FAIL": 1, "SKIP": 2, "NOT_EVALUATED": 2}[summary["result"]]


if __name__ == "__main__":
    raise SystemExit(main())
