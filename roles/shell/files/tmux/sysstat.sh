#!/usr/bin/env bash
# Emit a styled tmux status segment: CPU / MEM / GPU / DISK.
# Called from tmux.conf status-right via #(), passed the client width as $1.
# macOS only; degrades to "--" for any metric the host can't report. Colors
# mirror the tmux.conf palette.
#
# Responsive: on narrow clients the least-useful segments drop out, DISK first
# then GPU, so the bar never overflows a small screen.
set -euo pipefail

width="${1:-999}"       # tmux client width in columns; assume wide if unset
hide_disk=120           # below this many columns, drop DISK
hide_gpu=100            # below this many columns, drop GPU too

label="#[fg=#6c7086]"   # muted
value="#[fg=#cdd6f4]"   # text
sep="  "

# CPU: 100 - idle%, from `top` field "<n>% idle".
# Percentages are right-aligned to two digits so the layout holds steady below 10%.
cpu=$(top -l1 -n0 2>/dev/null \
  | awk '/CPU usage/ {gsub(/%/,"",$7); printf "%2d", 100-$7}') || cpu=""
[ -n "$cpu" ] && cpu="${cpu}%" || cpu="--"

# MEM: 100 - system-wide free percentage.
mem=$(memory_pressure 2>/dev/null \
  | awk '/free percentage/ {gsub(/%/,"",$NF); printf "%2d", 100-$NF}') || mem=""
[ -n "$mem" ] && mem="${mem}%" || mem="--"

# A segment is only worth computing if it will be shown. CPU and MEM always
# fit; GPU and DISK are gated on the client width so the bar stays clean on
# small screens.
seg() { printf '%s%s %s%s' "$label" "$1" "$value" "$2"; }

out="$(seg CPU "$cpu")$sep$(seg MEM "$mem")"

# GPU: IOAccelerator "Device Utilization %" (Apple Silicon / most GPUs).
if [ "$width" -ge "$hide_gpu" ]; then
  gpu=$(ioreg -r -d 1 -c IOAccelerator 2>/dev/null \
    | grep -o '"Device Utilization %"=[0-9]*' | head -1 | grep -o '[0-9]*$') || gpu=""
  [ -n "$gpu" ] && gpu="$(printf '%2d%%' "$gpu")" || gpu="--"
  out="$out$sep$(seg GPU "$gpu")"
fi

# DISK: available space on the root volume.
if [ "$width" -ge "$hide_disk" ]; then
  disk=$(df -h / 2>/dev/null | awk 'NR==2 {print $4}') || disk=""
  [ -n "$disk" ] || disk="--"
  out="$out$sep$(seg DISK "$disk")"
fi

printf '%s' "$out"
