#!/usr/bin/env python3
"""Generate the deterministic WeMeet standard-media-v1 reference fixture."""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import struct
import wave
from pathlib import Path

from PIL import Image, ImageDraw


SAMPLE_RATE = 48_000
AUDIO_FRAME_MS = 20
AUDIO_SAMPLES = SAMPLE_RATE * AUDIO_FRAME_MS // 1000
VIDEO_FRAME_MS = 40
CUE_PERIOD_MS = 2_000
CUE_DURATION_MS = 160


def _audio_frame(capture_ms: int) -> bytes:
    samples = []
    for offset in range(AUDIO_SAMPLES):
        absolute_sample = capture_ms * SAMPLE_RATE // 1000 + offset
        base = 4200.0 * math.sin(2.0 * math.pi * 440.0 * absolute_sample / SAMPLE_RATE)
        cue = 0.0
        if capture_ms % CUE_PERIOD_MS < CUE_DURATION_MS:
            cue = 2600.0 * math.sin(2.0 * math.pi * 1000.0 * absolute_sample / SAMPLE_RATE)
        samples.append(max(-32768, min(32767, round(base + cue))))
    return struct.pack(f"<{len(samples)}h", *samples)


def _video_frame(stream: str, frame_id: int, capture_ms: int) -> Image.Image:
    size = (640, 480) if stream == "camera" else (1280, 720)
    background = (28, 38, 68) if stream == "camera" else (245, 247, 250)
    image = Image.new("RGB", size, background)
    draw = ImageDraw.Draw(image)
    if stream == "camera":
        for x in range(0, size[0], 80):
            draw.line((x, 0, x, size[1]), fill=(90, 120, 180), width=2)
        for y in range(0, size[1], 60):
            draw.line((0, y, size[0], y), fill=(90, 120, 180), width=2)
        x = frame_id * 9 % (size[0] - 96)
        y = frame_id * 5 % (size[1] - 96)
        draw.rectangle((x, y, x + 95, y + 95), fill=(240, 90, 70))
    else:
        draw.rectangle((0, 0, size[0], 71), fill=(35, 61, 95))
        for row in range(7):
            y = 160 + row * 68
            draw.rectangle((36, y, 796 + (row % 3) * 90, y + 23), fill=(170 + row * 8, 190, 215))
        x = 820 + frame_id * 11 % 320
        y = 170 + frame_id * 7 % 380
        draw.rectangle((x, y, x + 119, y + 89), fill=(60, 170, 120))
    if stream == "screen" and capture_ms % CUE_PERIOD_MS < CUE_DURATION_MS:
        # Match MeetingDialog::produceSyntheticScreenFrame and the A/V-sync
        # analyzer: a black 112x112 ring with an 80x80 white center.
        draw.rectangle((size[0] - 136, 88, size[0] - 25, 199), fill=(0, 0, 0))
        draw.rectangle((size[0] - 120, 104, size[0] - 41, 183), fill=(255, 255, 255))
    return image


def generate_fixture(output: Path, duration_seconds: int = 4) -> dict[str, object]:
    output.mkdir(parents=True, exist_ok=True)
    audio_bytes = bytearray()
    audio_index = [
        "capture_ms\toffset\tsize\tsample_rate\tchannels\tsamples\tarrival_ms\tframe_id\tssrc"
    ]
    audio_frames = duration_seconds * 1000 // AUDIO_FRAME_MS
    for frame_id in range(audio_frames):
        capture_ms = frame_id * AUDIO_FRAME_MS
        frame = _audio_frame(capture_ms)
        offset = len(audio_bytes)
        audio_bytes.extend(frame)
        audio_index.append(
            f"{capture_ms}\t{offset}\t{len(frame)}\t{SAMPLE_RATE}\t1\t{AUDIO_SAMPLES}"
            f"\t{capture_ms}\t{frame_id}\t0"
        )
    (output / "ref_audio.pcm").write_bytes(audio_bytes)
    (output / "ref_audio.tsv").write_text("\n".join(audio_index) + "\n", encoding="utf-8")
    with wave.open(str(output / "reference-audio.wav"), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(SAMPLE_RATE)
        wav.writeframes(audio_bytes)

    video_frames = duration_seconds * 1000 // VIDEO_FRAME_MS
    for stream in ("camera", "screen"):
        payload = bytearray()
        index = ["capture_ms\toffset\tsize\twidth\theight\tarrival_ms\tframe_id"]
        timeline = ["capture_ms\tarrival_ms\twidth\theight\tframe_id"]
        for frame_id in range(video_frames):
            capture_ms = frame_id * VIDEO_FRAME_MS
            image = _video_frame(stream, frame_id, capture_ms)
            timeline.append(
                f"{capture_ms}\t{capture_ms}\t{image.width}\t{image.height}\t{frame_id}"
            )
            if capture_ms % 1000:
                continue
            encoded = io.BytesIO()
            image.save(encoded, format="PNG", optimize=False)
            png = encoded.getvalue()
            offset = len(payload)
            payload.extend(png)
            index.append(
                f"{capture_ms}\t{offset}\t{len(png)}\t{image.width}\t{image.height}"
                f"\t{capture_ms}\t{frame_id}"
            )
        (output / f"ref_{stream}.bin").write_bytes(payload)
        (output / f"ref_{stream}.tsv").write_text("\n".join(index) + "\n", encoding="utf-8")
        (output / f"ref_{stream}_frames.tsv").write_text(
            "\n".join(timeline) + "\n", encoding="utf-8"
        )

    files = {}
    for path in sorted(output.iterdir()):
        if path.name == "manifest.json" or not path.is_file():
            continue
        files[path.name] = {
            "bytes": path.stat().st_size,
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        }
    manifest: dict[str, object] = {
        "schema_version": "standard-media/v1",
        "duration_seconds": duration_seconds,
        "audio": {
            "encoding": "pcm_s16le",
            "sample_rate": SAMPLE_RATE,
            "channels": 1,
            "frame_ms": AUDIO_FRAME_MS,
            "base_tone_hz": 440,
        },
        "video": {
            "frame_ms": VIDEO_FRAME_MS,
            "camera": {"width": 640, "height": 480},
            "screen": {"width": 1280, "height": 720},
        },
        "sync_cue": {"period_ms": CUE_PERIOD_MS, "duration_ms": CUE_DURATION_MS},
        "files": files,
    }
    (output / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--duration-seconds", type=int, default=4)
    args = parser.parse_args()
    if args.duration_seconds < 2 or args.duration_seconds > 60:
        parser.error("--duration-seconds must be between 2 and 60")
    manifest = generate_fixture(args.output, args.duration_seconds)
    print(json.dumps({"output": str(args.output), "schema_version": manifest["schema_version"]}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
