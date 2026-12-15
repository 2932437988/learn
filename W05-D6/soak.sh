#!/usr/bin/env bash
# W05-D6 30 分钟压测取证脚本：固定采集窗口，量 CPU/上下文切换/主线程占用。
# 放在 ~/yyx/W05-D6/soak.sh，chmod +x 后运行：
#   cd ~/yyx/W05-D6 && ./soak.sh 1800
# 参数 1800 = 秒数（30 分钟）；快速试跑可用 ./soak.sh 60。
# 第二参数可指定日志目录：测 D5 基线时传 ~/yyx/W05-D5/perf_logs，
#   与 D6 的 perf_logs 分开存放，避免优化前后数据混在一起。
#
# 前置：load_source.py 与 ros2_monitor 都已启动，且 qt_monitor PID 已找到。
#
# perf 权限自适应（2026-12-14 修订）：
#   perf_event_paranoid=2（Ubuntu 常见默认）下普通用户可用软件事件；
#   若系统加固把该值设为 4，普通用户连 task-clock 都会被拒。脚本会：
#     1) 探测普通用户 perf 是否可用；
#     2) 不可用且有免密 sudo → 用 sudo perf 采集；
#     3) 都没有 → 跳过 perf，仅保留 top -H（top 读 /proc，不需要特权），
#        并在 perf 日志里写明原因。压测不会被 perf 权限卡住。
#   要恢复普通用户 perf：sudo sysctl -w kernel.perf_event_paranoid=2（详见教程 3.5）。

set -euo pipefail

DURATION="${1:-1800}"
OUTDIR="${2:-${HOME}/yyx/W05-D6/perf_logs}"
PID="$(pgrep -x qt_monitor | head -1 || true)"

if [[ -z "${PID}" ]]; then
  echo "ERROR: 找不到 qt_monitor 进程。先启动 ros2 run ros2_monitor qt_monitor。"
  exit 1
fi

mkdir -p "${OUTDIR}"
STAMP="$(date +%Y%m%d-%H%M%S)"
PARANOID="$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo unknown)"
echo "PID=${PID} duration=${DURATION}s outdir=${OUTDIR} perf_event_paranoid=${PARANOID}"

# 0) perf 权限探测：用一条瞬时命令即可判定，不需要 -p / --timeout。
PERF_CMD=(perf)
if ! perf stat -e task-clock /bin/true >/dev/null 2>&1; then
  echo "perf: 普通用户被拒（perf_event_paranoid=${PARANOID}），尝试免密 sudo ..."
  if sudo -n true 2>/dev/null; then
    PERF_CMD=(sudo perf)
    echo "perf: 免密 sudo 可用，改用它采集。"
  else
    echo "perf: 免密 sudo 不可用，本轮跳过 perf，仅采集 top -H。"
    echo "      恢复方法：sudo sysctl -w kernel.perf_event_paranoid=2 后重跑（见教程 3.5）。"
    PERF_CMD=()
  fi
fi

# 1) top -H 抓线程级 CPU：每 5 秒采一帧，采 DURATION/5 帧，后台跑。
# -H 展开线程，能看到 GUI 主线程与 executor 线程各自的 %CPU（man top: -H/--threads-show）。
TOP_FRAMES=$(( DURATION / 5 ))
(
  top -b -H -p "${PID}" -d 5 -n "${TOP_FRAMES}" > "${OUTDIR}/top-${STAMP}.txt" 2>&1
) &
TOP_PID=$!

# 2) perf stat 按 PID 采样软件事件，--timeout 毫秒后自动停止并打印统计。
# -p 统计已有进程（man perf-stat: -p/--pid）；--timeout 单位毫秒。
PERF_LOG="${OUTDIR}/perf-${STAMP}.txt"
if ((${#PERF_CMD[@]})); then
  "${PERF_CMD[@]}" stat -p "${PID}" \
    --timeout "$(( DURATION * 1000 ))" \
    -e task-clock,context-switches,cpu-migrations,page-faults \
    2> "${PERF_LOG}" || true
else
  {
    echo "PERF SKIPPED at $(date -Is)"
    echo "perf_event_paranoid=${PARANOID} (普通用户 perf 被拒，且免密 sudo 不可用)"
    echo "本轮 CPU 判据以 top-${STAMP}.txt 的线程级 %CPU 为准。"
    echo "要补采 perf：sudo sysctl -w kernel.perf_event_paranoid=2 后重跑本脚本。"
  } > "${PERF_LOG}"
fi

wait "${TOP_PID}" 2>/dev/null || true

echo "完成。日志："
echo "  ${PERF_LOG}"
echo "  ${OUTDIR}/top-${STAMP}.txt"
echo "判据：对照 README 性能对照表，context-switches/s 与主线程 %CPU 应低于优化前。"
