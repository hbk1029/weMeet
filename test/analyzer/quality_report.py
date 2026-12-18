#!/usr/bin/env python3
"""Build the RTC-T5 basic objective-quality JSON report."""

from __future__ import annotations

import argparse
import importlib.util
import json
from pathlib import Path

try:
    from .audio_quality import analyze_audio
    from .video_quality import analyze_video
except ImportError:
    from audio_quality import analyze_audio
    from video_quality import analyze_video


def build_quality_report(reference_dir: Path, receiver_dir: Path) -> dict[str, object]:
    metrics = {
        "audio": analyze_audio(reference_dir, receiver_dir),
        "camera": analyze_video(reference_dir, receiver_dir, "camera"),
        "screen": analyze_video(reference_dir, receiver_dir, "screen"),
    }
    optional = {}
    for metric, module in (("pesq", "pesq"), ("stoi", "pystoi")):
        dependency_available = importlib.util.find_spec(module) is not None
        optional[metric] = {
            "dependency_status": "available" if dependency_available else "missing",
            "status": "not_evaluated" if dependency_available else "missing",
            "value": None,
            "reason": (
                "optional analyzer is not part of the basic quality gate"
                if dependency_available else f"optional dependency {module} is missing"
            ),
        }
    optional["vmaf"] = {
        "dependency_status": "not_checked",
        "status": "missing",
        "value": None,
        "reason": "VMAF analyzer adapter is not implemented",
    }
    statuses = [item.get("status") for item in metrics.values()]
    status = "evaluated" if all(value == "evaluated" for value in statuses) else "not_evaluated"
    return {
        "schema_version": "rtc-objective-quality/v1",
        "status": status,
        "pass": bool(
            status == "evaluated"
            and all(item.get("pass") is True for item in metrics.values())
        ),
        "metrics": metrics,
        "optional_metrics": optional,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference_dir", type=Path)
    parser.add_argument("receiver_dir", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = build_quality_report(args.reference_dir, args.receiver_dir)
    payload = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(payload, encoding="utf-8")
    print(payload, end="")
    if result["status"] != "evaluated":
        return 2
    return 0 if result["pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
