#!/usr/bin/env bash
set -euo pipefail

interface=""
dry_run=0
state_dir="/run/wemeet-netem"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --interface) interface="$2"; shift 2 ;;
    --dry-run) dry_run=1; shift ;;
    -h|--help) echo "usage: cleanup.sh [--interface IFACE] [--dry-run]"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [[ -z "$interface" ]]; then
  interface="$(ip -o route show default | awk 'NR==1 {print $5}')"
fi
state_file="$state_dir/$interface.state"
if [[ ! -f "$state_file" ]]; then
  echo "NETEM_CLEAN_NO_STATE interface=$interface"
  exit 0
fi

direction="both"
original_root=""
# The file is written by apply.sh with shell-escaped scalar values only.
# shellcheck disable=SC1090
source "$state_file"
ifb="${ifb:-ifb-wemeet}"

run() {
  printf '+'
  printf ' %q' "$@"
  printf '\n'
  if (( ! dry_run )); then "$@" 2>/dev/null || true; fi
}

if (( ! dry_run )); then
  (( EUID == 0 )) || { echo "cleanup.sh must run as root unless --dry-run is used" >&2; exit 1; }
fi

if [[ "$direction" == "ingress" || "$direction" == "both" ]]; then
  run tc qdisc del dev "$interface" ingress
  run tc qdisc del dev "$ifb" root
  run ip link set dev "$ifb" down
  run ip link delete dev "$ifb" type ifb
fi
if [[ "$direction" == "egress" || "$direction" == "both" ]]; then
  run tc qdisc del dev "$interface" root
  if [[ "$original_root" == "fq_codel" ]]; then
    run tc qdisc replace dev "$interface" root fq_codel
  elif [[ "$original_root" == "pfifo_fast" ]]; then
    run tc qdisc replace dev "$interface" root pfifo_fast
  fi
fi
if (( dry_run )); then
  echo "NETEM_CLEAN_DRY_RUN interface=$interface"
  exit 0
fi

# Individual deletes are best-effort because partially applied state is valid
# cleanup input. Decide success from the resulting state and retain ownership
# evidence when restoration is incomplete so a later cleanup can retry.
if ! qdisc_output="$(tc qdisc show dev "$interface" 2>/dev/null)"; then
  echo "unable to verify qdisc state for $interface" >&2
  exit 1
fi
cleanup_errors=()
if [[ "$direction" == "ingress" || "$direction" == "both" ]]; then
  if grep -Eq 'qdisc ingress .* parent ffff:' <<<"$qdisc_output"; then
    cleanup_errors+=("ingress qdisc remains on $interface")
  fi
  if ip link show dev "$ifb" >/dev/null 2>&1; then
    cleanup_errors+=("IFB $ifb still exists")
  fi
fi
if [[ "$direction" == "egress" || "$direction" == "both" ]]; then
  current_root="$(awk '{ for (field = 1; field <= NF; ++field) if ($field == "root") { print $2; exit } }' <<<"$qdisc_output")"
  if [[ -n "$original_root" && "$current_root" != "$original_root" ]]; then
    cleanup_errors+=("root qdisc is $current_root, expected $original_root")
  elif [[ -z "$original_root" ]] \
      && grep -Eq 'qdisc (prio|netem) .* root' <<<"$qdisc_output"; then
    cleanup_errors+=("WeMeet root qdisc remains on $interface")
  fi
fi
if (( ${#cleanup_errors[@]} > 0 )); then
  printf 'NETEM_CLEAN_FAILED: %s\n' "${cleanup_errors[*]}" >&2
  exit 1
fi

rm -f -- "$state_file"
echo "NETEM_CLEAN interface=$interface"
