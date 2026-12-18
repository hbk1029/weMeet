#!/usr/bin/env python3
"""Report required and optional RTC objective-quality Python dependencies."""

from __future__ import annotations

import importlib.util
import json


def main() -> int:
    required = {name: bool(importlib.util.find_spec(name)) for name in ("numpy", "PIL")}
    optional = {name: bool(importlib.util.find_spec(name)) for name in ("scipy", "pesq", "pystoi")}
    result = {
        "required": required,
        "optional": optional,
        "status": "ready" if all(required.values()) else "missing_required",
    }
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result["status"] == "ready" else 1


if __name__ == "__main__":
    raise SystemExit(main())
