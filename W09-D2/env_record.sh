#!/usr/bin/env bash
# W09-D2 环境与载荷记录器：把消息大小、CPU 负载、内核版本、steal time、时钟分辨率写入 env.txt
# 用法：./env_record.sh [输出路径]   默认 ./env.txt
# 判据：输出文件含 payload_size=2764800 / kernel=Linux ... / cpu_model=... / cpu_steal_pct_1s=...
set -euo pipefail

out="${1:-env.txt}"

read_stat() {
  awk '/^cpu / {print $2+$3+$4+$5+$6+$7+$8+$9, $9}' /proc/stat
}

set -- $(read_stat)
total1="$1"
steal1="$2"
sleep 1
set -- $(read_stat)
total2="$1"
steal2="$2"
steal_pct="$(awk -v t="$((total2 - total1))" -v s="$((steal2 - steal1))" \
  'BEGIN { printf "%.2f", (t > 0 ? s / t * 100.0 : 0.0) }')"

clock_res="$(python3 -c 'import time; print(time.clock_getres(time.CLOCK_MONOTONIC))')"

{
  echo "# W09-D2 environment and payload record (generated $(date -Is))"
  echo "date=$(date -Is)"
  echo "kernel=$(uname -srm)"
  echo "kernel_release=$(uname -r)"
  echo "arch=$(uname -m)"
  echo "cpu_model=$(LC_ALL=C lscpu 2>/dev/null | awk -F: '/^Model name:/ {gsub(/^[ \t]+/, "", $2); print $2; exit}'; awk -F: '/^model name/ {gsub(/^[ \t]+/, "", $2); print $2; exit}' /proc/cpuinfo | head -1)"
  echo "cpu_cores=$(nproc)"
  echo "cpu_threads=$(LC_ALL=C lscpu 2>/dev/null | awk -F: '/^CPU\(s\):/ {gsub(/^[ \t]+/, "", $2); print $2; exit}')"
  echo "cpu_mhz=$(LC_ALL=C lscpu 2>/dev/null | awk -F: '/^CPU MHz:/ {gsub(/^[ \t]+/, "", $2); print $2; exit}')"
  echo "mem_total_kb=$(awk '/^MemTotal:/ {print $2}' /proc/meminfo)"
  echo "loadavg=$(cut -d' ' -f1-3 /proc/loadavg)"
  echo "cpu_steal_pct_1s=${steal_pct}"
  echo "clock_getres_monotonic=${clock_res}"
  echo "gxx=$(g++ --version | head -1)"
  echo "time_bin=$(command -v /usr/bin/time || echo missing)"
  echo "stress_ng=$(command -v stress-ng || echo missing)"
  echo "width=1280"
  echo "height=720"
  echo "channels=3"
  echo "encoding=rgb8"
  echo "payload_size=2764800"
  echo "frame_header_bytes=40"
  echo "wire_bytes=2764840"
  echo "fps_hint=30"
  echo "bandwidth_at_30fps_mb_s=82.944"
  echo "bandwidth_at_30fps_mib_s=79.10"
} > "$out"

echo "ENV_RECORD: path=${out} payload_size=2764800 wire_bytes=2764840 kernel=$(uname -srm) cpu_steal_pct_1s=${steal_pct}"