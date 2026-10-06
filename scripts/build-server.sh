#!/usr/bin/env bash
set -euo pipefail

export QT_SELECT="${QT_SELECT:-qt5}"

configuration="${1:-Release}"
profile="${2:-dev}"
telemetry="${3:-Normal}"
case "$configuration" in
    Debug|Release) ;;
    *) echo "Configuration must be Debug or Release" >&2; exit 2 ;;
esac
case "$profile" in
    dev|staging|prod) ;;
    *) echo "Profile must be dev, staging, or prod" >&2; exit 2 ;;
esac
case "$telemetry" in
    Normal|RtcTelemetry) ;;
    *) echo "Telemetry mode must be Normal or RtcTelemetry" >&2; exit 2 ;;
esac

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
server_dir="$repo_root/WeMeetServer"
config_lower="$(printf '%s' "$configuration" | tr '[:upper:]' '[:lower:]')"
other_config="debug"
if [[ "$configuration" == "Debug" ]]; then other_config="release"; fi
telemetry_suffix=""
if [[ "$telemetry" == "RtcTelemetry" ]]; then telemetry_suffix="-rtc-test"; fi
build_dir="${WEMEET_SERVER_BUILD_DIR:-$repo_root/build/server-$config_lower$telemetry_suffix}"
dist_dir="${WEMEET_SERVER_DIST_DIR:-$repo_root/dist/server-$config_lower$telemetry_suffix}"
profile_path="$repo_root/config/$profile/server.conf.example"
jobs="${WEMEET_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || printf '2')}"

for tool in qmake make g++; do
    command -v "$tool" >/dev/null || { echo "Required tool not found: $tool" >&2; exit 1; }
done
[[ -f "$profile_path" ]] || { echo "Server profile not found: $profile_path" >&2; exit 1; }
[[ "$(awk 'NF { count++ } END { print count+0 }' "$profile_path")" == "3" ]] || {
    echo "Server profile must contain exactly three non-empty lines: $profile_path" >&2
    exit 1
}

git_commit="${WEMEET_GIT_COMMIT:-}"
if [[ -z "$git_commit" ]] && git -C "$repo_root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    git_commit="$(git -C "$repo_root" rev-parse --short=12 HEAD)"
    if [[ -n "$(git -C "$repo_root" status --porcelain --untracked-files=no)" ]]; then
        git_commit="${git_commit}_dirty"
    fi
fi
git_commit="${git_commit:-unknown}"
if [[ "$configuration" == "Release" && "$git_commit" == "unknown" ]]; then
    echo "Release builds require a Git commit. Build from a Git checkout or set WEMEET_GIT_COMMIT." >&2
    exit 1
fi

mkdir -p "$build_dir" "$dist_dir"
cd "$build_dir"
qmake_args=("$server_dir/WeMeetServer.pro" "CONFIG-=$other_config" "CONFIG+=$config_lower" "WEMEET_GIT_COMMIT=$git_commit")
if [[ "$telemetry" == "RtcTelemetry" ]]; then qmake_args+=("CONFIG+=rtc_test_telemetry"); fi
qmake "${qmake_args[@]}"
make clean
make -j"$jobs"

install -m 0755 WeMeetServer "$dist_dir/WeMeetServer"
install -m 0644 "$profile_path" "$dist_dir/server.conf"
"$dist_dir/WeMeetServer" --version | tee "$dist_dir/build-info.txt"
echo "Server artifact: $dist_dir"
