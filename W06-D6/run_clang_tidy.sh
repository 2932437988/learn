#!/usr/bin/env bash
# W06-D4：对拷贝后的 ros2_monitor 跑 clang-tidy，统计警告。
# 用法：cd ~/yyx/W06-D4 && ./run_clang_tidy.sh
# 判据：logs/clang-tidy.log 里 warning/error 计数为 0（或逐条登记到自查清单并说明理由）。
set -euo pipefail

WS_DIR="$(cd "$(dirname "$0")" && pwd)"
PKG="ros2_monitor"
BUILD_DIR="${WS_DIR}/build-tidy"
LOG_DIR="${WS_DIR}/logs"
mkdir -p "${LOG_DIR}"

echo "[1/4] 前置（clang-tidy-14 / ROS）..."
command -v clang-tidy-14 >/dev/null 2>&1 || {
  echo "clang-tidy-14 不在 PATH，先装：sudo apt install -y clang-tidy-14" >&2
  exit 1
}
set +u
. /opt/ros/humble/setup.sh
set -u

echo "[2/4] 生成 compile_commands.json（clang-tidy 的地图）..."
cd "${WS_DIR}"
# ament_cmake 默认导出编译数据库；显式开一次，避免不同发行版默认值不一致。
colcon build --packages-select "${PKG}" \
  --build-base "${BUILD_DIR}" --install-base "${WS_DIR}/install-tidy" \
  --cmake-args -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
CC="${BUILD_DIR}/${PKG}/compile_commands.json"
if [[ ! -f "${CC}" ]]; then
  echo "找不到 ${CC}，colcon 没导出编译数据库" >&2
  exit 1
fi
echo "编译数据库就位：${CC}（$(grep -c '"file"' "${CC}") 条）"

echo "[3/4] clang-tidy 扫源码..."
# 只分析项目自己的 .cpp（头文件经 HeaderFilterRegex 间接分析）。
# -quiet 抑制进度噪声；|| true 兜住退出码，靠日志判据判定，避免 set -e 静默中断。
clang-tidy-14 -p "${BUILD_DIR}/${PKG}" \
  -header-filter='.*ros2_monitor.*' \
  "${WS_DIR}/${PKG}/src/main.cpp" \
  "${WS_DIR}/${PKG}/src/mainwindow.cpp" \
  >"${LOG_DIR}/clang-tidy.log" 2>&1 || true

echo "[4/4] 汇总（按诊断性质分类，不按裸 warning 计数）..."
# clang-analyzer-* 是 path-sensitive 诊断，不受 -header-filter 约束：
# 从项目调用点进入 Qt 头的 new 仍会报，位置落在 /usr/include/.../qtimer.h。
# 已知假阳性（LLVM Bug 40367 / GitHub llvm-project#39713）：
#   QTimer::singleShot 内部 new 的 QFunctorSlotObject 由 Qt 连接对象引用计数接管并 delete，
#   静态分析器看不到跨动态库的释放路径，故误报。
# 判据：这类"位置在 /usr/include + NewDeleteLeaks + 调用链含 singleShot/QFunctorSlotObject"的
# 诊断登记为假阳性；其余 warning/error 一律算真问题，必须为 0。
# 明细走 stderr，stdout 只输出三个数供 read 读取。
read -r REAL_WARN FP_WARN REAL_ERR < <(awk '
  function flush() {
    if (kind == "") return
    if (kind == "warning") {
      if (block ~ /clang-analyzer-cplusplus\.NewDeleteLeaks/ &&
          block ~ /QTimer::singleShot|QFunctorSlotObject/ &&
          block ~ /\/usr\/include\//) { fp++ }
      else { real++; print "  [项目真警告] " head > "/dev/stderr" }
    } else {
      err++; print "  [error] " head > "/dev/stderr"
    }
    block = ""; kind = ""; head = ""
  }
  /warning:/ { flush(); kind = "warning"; head = $0; block = $0 "\n"; next }
  /error:/   { flush(); kind = "error";   head = $0; block = $0 "\n"; next }
  /^[0-9]+ warnings? generated\.$/ { flush(); next }
  { if (kind != "") block = block $0 "\n" }
  END { flush(); print real+0, fp+0, err+0 }
' "${LOG_DIR}/clang-tidy.log")

echo "clang-tidy 诊断：项目真警告 ${REAL_WARN} 处 / Qt 已知假阳性 ${FP_WARN} 处 / error ${REAL_ERR} 处"
if [[ "${REAL_WARN}" -eq 0 && "${REAL_ERR}" -eq 0 ]]; then
  echo "clang-tidy 判据通过：项目代码零警告（第三方假阳性 ${FP_WARN} 处已登记，见日志与自查清单）"
else
  echo "项目代码有 ${REAL_WARN} 处真警告 / ${REAL_ERR} 处 error，见 ${LOG_DIR}/clang-tidy.log；逐条登记到自查清单，别关掉整个检查族凑零" >&2
fi
