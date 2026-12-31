#!/usr/bin/env bash
# W09-D1 单轮计时/CPU 采集包装器：运行任意 benchmark 命令并写 runN.meta
# 用法：./measure.sh <meta_path> <csv_path> <expected_frames> -- <command...>
# 判据：输出 MEASURE: status=0 ... csv_lines=10001/10001；meta 含 status=ok 与 wall_s/cpu_user_s/cpu_sys_s/cpu_pct
set -euo pipefail

if [ "$#" -lt 5 ] || [ "$4" != "--" ]; then
  echo "usage: $0 <meta_path> <csv_path> <expected_frames> -- <command...>" >&2
  exit 2
fi
meta="$1"
csv="$2"
expected="$3"
shift 3
shift  # 吃掉 "--"

if ! command -v /usr/bin/time >/dev/null 2>&1; then
  echo "缺少 /usr/bin/time：sudo apt install -y time" >&2
  exit 2
fi

raw="$(mktemp)"
trap 'rm -f "$raw"' EXIT

set +e
/usr/bin/time -f '%e %U %S %M' -o "$raw" -- "$@"
status=$?
set -e

if [ -s "$raw" ]; then
  read -r wall user sys rss < "$raw"
else
  wall=0; user=0; sys=0; rss=0
fi
if [ -f "$csv" ]; then
  lines="$(wc -l < "$csv")"
else
  lines=0
fi
want="$((expected + 1))"
now="$(date -Is)"

{
  echo "# W09-D1 benchmark meta (generated ${now})"
  echo "status=$([ "$status" -eq 0 ] && echo ok || echo fail)"
  echo "command=$*"
  echo "frames=${expected}"
  echo "csv_lines=${lines}"
  echo "wall_s=${wall}"
  echo "cpu_user_s=${user}"
  echo "cpu_sys_s=${sys}"
  echo "max_rss_kb=${rss}"
  echo "kernel=$(uname -srm)"
  echo "date=${now}"
} > "$meta"

python3 - "$wall" "$user" "$sys" <<'PY' >> "$meta"
import sys
w, u, s = map(float, sys.argv[1:4])
print("cpu_pct=%.2f" % (((u + s) / w * 100.0) if w > 0 else 0.0))
PY

echo "MEASURE: status=${status} wall_s=${wall} cpu_user_s=${user} cpu_sys_s=${sys} csv_lines=${lines}/${want} meta=${meta}"
[ "$status" -eq 0 ] && [ "$lines" -eq "$want" ]
