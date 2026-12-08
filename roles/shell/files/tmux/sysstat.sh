#!/usr/bin/env bash
# Emit a styled tmux status segment: CPU / MEM / GPU / DISK.
# Called from tmux.conf status-right via #(), passed the client width as $1.
# macOS only; degrades to "--" for any metric the host can't report. Colors
# mirror the tmux.conf palette.
#
# Responsive: on narrow clients the least-useful segments drop out, DISK first
# then GPU, so the bar never overflows a small screen.
#
# Cost matters: tmux runs this every status-interval, including during macOS
# dark wakes, and the CPU time is billed to the terminal. CPU, MEM and GPU
# come from one compiled helper (sysstat-probe, built from sysstat-probe.c by
# the shell role) instead of `top -l1`, which alone cost ~1 s of CPU per run.
# Keep new work fork-free where possible (builtins, `printf -v`).
set -euo pipefail

width="${1:-999}"       # tmux client width in columns; assume wide if unset
hide_disk=120           # below this many columns, drop DISK
hide_gpu=100            # below this many columns, drop GPU too

label="#[fg=#6c7086]"   # muted
value="#[fg=#cdd6f4]"   # text
sep="  "

probe="${BASH_SOURCE[0]%/*}/sysstat-probe"
probe_state="${TMPDIR:-/tmp}/tmux-sysstat-cpu.$UID"

# The probe prints "<cpu> <mem> <gpu>" as whole percentages, "-" if unknown.
# CPU is busy time since its previous call; MEM is 100 - the system-wide free
# percentage that `memory_pressure` reports; GPU is IOAccelerator
# "Device Utilization %".
probe_out=$("$probe" "$probe_state" 2>/dev/null) || probe_out=""
read -r cpu mem gpu _ <<<"$probe_out"

# Percentages are right-aligned to two digits so the layout holds steady below 10%.
pct() {
  case "${!1:-}" in
    ''|*[!0-9]*) printf -v "$1" '%s' "--" ;;
    *)           printf -v "$1" '%2d%%' "${!1}" ;;
  esac
}
pct cpu; pct mem; pct gpu

out=""
seg() { out="$out${out:+$sep}$label$1 $value$2"; }

seg CPU "$cpu"
seg MEM "$mem"
[ "$width" -lt "$hide_gpu" ] || seg GPU "$gpu"

# DISK: available space on the root volume.
if [ "$width" -ge "$hide_disk" ]; then
  disk=$(df -h / 2>/dev/null | awk 'NR==2 {print $4}') || disk=""
  seg DISK "${disk:---}"
fi

printf '%s' "$out"
