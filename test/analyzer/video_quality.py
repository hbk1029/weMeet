#!/usr/bin/env python3
"""RTC-T5 video quality wrapper with black/repeated/freeze evidence."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

import numpy as np

try:
    from ..media_quality import _load_images, analyze_stream
except ImportError:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from media_quality import _load_images, analyze_stream


def analyze_video(reference_dir: Path, receiver_dir: Path, stream: str) -> dict[str, Any]:
    result = analyze_stream(reference_dir, receiver_dir, stream)
    if result.get("status") != "evaluated":
        return result
    images = _load_images(
        receiver_dir / f"deg_{stream}.bin", receiver_dir / f"deg_{stream}.tsv"
    )
    black_frames = 0
    for row in images:
        pixels = row["pixels"].astype(np.float64)
        luma = 0.299 * pixels[:, :, 0] + 0.587 * pixels[:, :, 1] + 0.114 * pixels[:, :, 2]
        if float(luma.mean()) < 8.0 and float(np.percentile(luma, 95)) < 16.0:
            black_frames += 1
    result["black_frame_count"] = black_frames
    result["black_frame_rate"] = black_frames / len(images) if images else None
    result["pass"] = bool(result.get("pass") and black_frames == 0)
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference_dir", type=Path)
    parser.add_argument("receiver_dir", type=Path)
    parser.add_argument("stream", choices=("camera", "screen"))
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    result = analyze_video(args.reference_dir, args.receiver_dir, args.stream)
    payload = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(payload, encoding="utf-8")
    print(payload, end="")
    if result.get("status") != "evaluated":
        return 2
    return 0 if result.get("pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())
