#!/usr/bin/env bash
set -euo pipefail

tcp_port="${1:-8080}"
udp_port="${2:-8081}"
service_name="wemeet-server"

[[ "$tcp_port" =~ ^[0-9]+$ && "$udp_port" =~ ^[0-9]+$ ]] || {
  echo "ports must be numeric" >&2
  exit 2
}

listens_on() {
  local mode="$1" port="$2"
  ss "-$mode" -H | awk -v suffix=":$port" '
    {
      for (field = 1; field <= NF; ++field) {
        if (length($field) >= length(suffix) \
            && index($field, suffix) == length($field) - length(suffix) + 1) found = 1
      }
    }
    END { exit found ? 0 : 1 }
  '
}

started_ms="$(date +%s%3N)"
sudo -n systemctl restart "$service_name"
for _ in $(seq 1 150); do
  if systemctl is-active --quiet "$service_name" \
      && listens_on ltn "$tcp_port" \
      && listens_on lun "$udp_port"; then
    ended_ms="$(date +%s%3N)"
    main_pid="$(systemctl show "$service_name" -p MainPID --value)"
    nrestarts="$(systemctl show "$service_name" -p NRestarts --value)"
    echo "RECOVERY main_pid=$main_pid nrestarts=$nrestarts duration_ms=$((ended_ms - started_ms))"
    exit 0
  fi
  sleep 0.1
done

systemctl status "$service_name" --no-pager >&2 || true
exit 1
