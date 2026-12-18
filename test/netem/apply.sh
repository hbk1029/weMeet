#!/usr/bin/env bash
set -Eeuo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
profiles_file="$script_dir/profiles.json"
profile=""
interface=""
direction="egress"
udp_port="8081"
peer_ip=""
dry_run=0
state_dir="/run/wemeet-netem"

usage() {
  echo "usage: apply.sh --profile NAME [--interface IFACE] [--direction ingress|egress|both] [--udp-port PORT] [--peer-ip IP] [--dry-run]" >&2
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) profile="$2"; shift 2 ;;
    --interface) interface="$2"; shift 2 ;;
    --direction) direction="$2"; shift 2 ;;
    --udp-port) udp_port="$2"; shift 2 ;;
    --peer-ip) peer_ip="$2"; shift 2 ;;
    --profiles) profiles_file="$2"; shift 2 ;;
    --dry-run) dry_run=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

[[ -n "$profile" ]] || { usage; exit 2; }
[[ "$direction" =~ ^(ingress|egress|both)$ ]] || { echo "invalid direction: $direction" >&2; exit 2; }
[[ "$udp_port" =~ ^[0-9]+$ ]] && (( udp_port >= 1 && udp_port <= 65535 )) || {
  echo "invalid UDP port: $udp_port" >&2; exit 2;
}
[[ -f "$profiles_file" ]] || { echo "profiles file not found: $profiles_file" >&2; exit 2; }
if [[ -z "$interface" ]]; then
  interface="$(ip -o route show default | awk 'NR==1 {print $5}')"
fi
[[ -n "$interface" ]] && ip link show dev "$interface" >/dev/null 2>&1 || {
  echo "network interface not found: $interface" >&2; exit 2;
}

read -r delay_ms jitter_ms loss_percent rate_kbit outage_seconds < <(
  python3 - "$profiles_file" "$profile" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="utf-8"))
item = data.get("profiles", {}).get(sys.argv[2])
if item is None:
    raise SystemExit(f"unknown netem profile: {sys.argv[2]}")
print(item["delay_ms"], item["jitter_ms"], item["loss_percent"],
      item["rate_kbit"], item.get("outage_seconds", 0))
PY
)

ifb="ifb-wemeet"
state_file="$state_dir/$interface.state"
netem=(netem delay "${delay_ms}ms" "${jitter_ms}ms" distribution normal
       loss random "${loss_percent}%" rate "${rate_kbit}kbit")

run() {
  printf '+'
  printf ' %q' "$@"
  printf '\n'
  if (( ! dry_run )); then "$@"; fi
}

if (( dry_run )); then
  echo "NETEM_DRY_RUN profile=$profile interface=$interface direction=$direction udp_port=$udp_port peer_ip=${peer_ip:-all}"
else
  (( EUID == 0 )) || { echo "apply.sh must run as root unless --dry-run is used" >&2; exit 1; }
  mkdir -p "$state_dir"
  [[ ! -e "$state_file" ]] || { echo "existing WeMeet netem state: $state_file; clean it first" >&2; exit 1; }
  original_root="$(tc qdisc show dev "$interface" | awk '
    { for (field = 1; field <= NF; ++field) if ($field == "root") { print $2; exit } }
  ')"
  case "$original_root" in
    ""|noqueue|mq|fq_codel|pfifo_fast) ;;
    *) echo "unsupported existing root qdisc '$original_root'; refusing to overwrite" >&2; exit 1 ;;
  esac
  if [[ "$direction" == "ingress" || "$direction" == "both" ]] \
      && ip link show dev "$ifb" >/dev/null 2>&1; then
    echo "existing IFB '$ifb' is not owned by this run; refusing to overwrite it" >&2
    exit 1
  fi
  printf 'interface=%q\ndirection=%q\noriginal_root=%q\nifb=%q\n' \
    "$interface" "$direction" "$original_root" "$ifb" > "$state_file"
  cleanup_on_error() {
    status=$?
    trap - ERR
    bash "$script_dir/cleanup.sh" --interface "$interface" >/dev/null 2>&1 || true
    exit "$status"
  }
  trap cleanup_on_error ERR
fi

peer_egress=()
peer_ingress=()
if [[ -n "$peer_ip" ]]; then
  peer_egress=(match ip dst "$peer_ip"/32)
  peer_ingress=(match ip src "$peer_ip"/32)
fi

if [[ "$direction" == "egress" || "$direction" == "both" ]]; then
  run tc qdisc replace dev "$interface" root handle 1: prio bands 3
  run tc qdisc replace dev "$interface" parent 1:3 handle 30: "${netem[@]}"
  run tc filter replace dev "$interface" protocol ip parent 1: prio 3 u32 \
    match ip protocol 17 0xff match ip sport "$udp_port" 0xffff \
    "${peer_egress[@]}" flowid 1:3
fi

if [[ "$direction" == "ingress" || "$direction" == "both" ]]; then
  run modprobe ifb numifbs=1
  if ! ip link show dev "$ifb" >/dev/null 2>&1; then
    run ip link add "$ifb" type ifb
  fi
  run ip link set dev "$ifb" up
  run tc qdisc replace dev "$ifb" root handle 1: "${netem[@]}"
  run tc qdisc replace dev "$interface" handle ffff: ingress
  run tc filter replace dev "$interface" parent ffff: protocol ip prio 3 u32 \
    match ip protocol 17 0xff match ip dport "$udp_port" 0xffff \
    "${peer_ingress[@]}" action mirred egress redirect dev "$ifb"
fi

if (( outage_seconds > 0 )); then
  echo "NETEM_RECOVERY_OUTAGE seconds=$outage_seconds"
  if [[ "$direction" == "egress" || "$direction" == "both" ]]; then
    run tc qdisc replace dev "$interface" parent 1:3 handle 30: netem loss 100%
  fi
  if [[ "$direction" == "ingress" || "$direction" == "both" ]]; then
    run tc qdisc replace dev "$ifb" root handle 1: netem loss 100%
  fi
  if (( ! dry_run )); then sleep "$outage_seconds"; fi
  if [[ "$direction" == "egress" || "$direction" == "both" ]]; then
    run tc qdisc replace dev "$interface" parent 1:3 handle 30: "${netem[@]}"
  fi
  if [[ "$direction" == "ingress" || "$direction" == "both" ]]; then
    run tc qdisc replace dev "$ifb" root handle 1: "${netem[@]}"
  fi
fi

trap - ERR
echo "NETEM_APPLIED profile=$profile interface=$interface direction=$direction"
