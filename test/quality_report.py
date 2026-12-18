#!/usr/bin/env python3
"""Compatibility entry point for the RTC-T5 objective-quality report."""

from __future__ import annotations

import json
import sys
from pathlib import Path

try:
    from .analyzer.quality_report import build_quality_report
except ImportError:
    from analyzer.quality_report import build_quality_report


def main(reference_dir: str, receiver_dir: str) -> dict[str, object]:
    result = build_quality_report(Path(reference_dir), Path(receiver_dir))
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return result


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(f"usage: python {sys.argv[0]} <reference_dir> <receiver_dir>")
        raise SystemExit(1)
    report = main(sys.argv[1], sys.argv[2])
    if report["status"] != "evaluated":
        raise SystemExit(2)
    raise SystemExit(0 if report["pass"] else 1)
