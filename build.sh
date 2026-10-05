#!/usr/bin/env bash
set -euo pipefail

configuration="${1:-Release}"
profile="${2:-dev}"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -W 2>/dev/null || pwd)"

powershell.exe -NoProfile -ExecutionPolicy Bypass \
    -File "$script_dir/scripts/build-client.ps1" \
    -Configuration "$configuration" \
    -Profile "$profile" \
    -Clean
