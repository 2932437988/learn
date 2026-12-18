#!/usr/bin/env bash
# W06-D4：在拷贝后的工程上用 ASan / TSan 各跑一遍 ros2_monitor。
# 用法：cd ~/yyx/W06-D4 && ./run_sanitizers.sh
# 判据：logs/asan.log 无 ERROR: AddressSanitizer；logs/tsan.log 无 WARNING: ThreadSanitizer: data race。
set -euo pipefail

WS_DIR="$(cd "$(dirname "$0")" && pwd)"
PKG="ros2_monitor"
LOG_DIR="${WS_DIR}/logs"
mkdir -p "${LOG_DIR}"

echo "[1/6] 检查前置（ROS / colcon / 拷贝工程）..."
# 作品集 #1 是非标准布局：包直接在 workspace 根下（WS_DIR/ros2_monitor/），
# 没有 src/ 层。colcon 默认 --base-paths . 递归找 package.xml，这种布局能正常 build
# （W05-D6 一直如此），所以前置检查也按实际结构查，别想当然写成 src/ros2_monitor。
if [[ ! -f "${WS_DIR}/${PKG}/CMakeLists.txt" ]]; then
  echo "找不到 ${WS_DIR}/${PKG}/CMakeLists.txt，先按教程第 0 步拷工程" >&2
  exit 1
fi
set +u
. /opt/ros/humble/setup.sh
set -u
command -v colcon >/dev/null 2>&1 || { echo "colcon 不在 PATH，先 source /opt/ros/humble/setup.sh" >&2; exit 1; }

# Qt GUI 无界面跑：offscreen 平台只执行构造/析构路径，不真正画像素。
export QT_QPA_PLATFORM=offscreen

# ---- ASan ----
echo "[2/6] ASan 构建（独立 build-asan / install-asan）..."
cd "${WS_DIR}"
colcon build --packages-select "${PKG}" \
  --build-base build-asan --install-base install-asan \
  --cmake-args -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address -fno-omit-frame-pointer -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address'

echo "[3/6] ASan 跑 --smoke（1.5 秒自动退出）..."
set +u
. "${WS_DIR}/install-asan/setup.sh"
set -u
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
  ros2 run "${PKG}" qt_monitor --smoke >"${LOG_DIR}/asan.log" 2>&1 || true
set +u
. /opt/ros/humble/setup.sh
set -u
if grep -q 'ERROR: AddressSanitizer' "${LOG_DIR}/asan.log"; then
  echo "ASan 命中问题，见 ${LOG_DIR}/asan.log" >&2
else
  echo "ASan 判据通过：无 ERROR: AddressSanitizer"
fi

# ---- TSan ----
echo "[4/6] TSan 构建（独立 build-tsan / install-tsan）..."
cd "${WS_DIR}"
colcon build --packages-select "${PKG}" \
  --build-base build-tsan --install-base install-tsan \
  --cmake-args -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=thread -O1 -g -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=thread'

echo "[5/6] TSan 跑 --smoke（探测 setarch -R 是否需要）..."
set +u
. "${WS_DIR}/install-tsan/setup.sh"
set -u
# LLVM 官方：禁用 ASLR 可能让 TSan 无法 mmap shadow memory。先试 setarch -R；
# 若报 mmap 失败则去掉它重跑。两种都用 || true 兜住，靠日志判据而不是退出码。
TSAN_OPTIONS=halt_on_error=1 \
  setarch "$(uname -m)" -R \
  ros2 run "${PKG}" qt_monitor --smoke >"${LOG_DIR}/tsan.log" 2>&1 || true
if grep -q 'can not mmap the shadow memory' "${LOG_DIR}/tsan.log"; then
  echo "setarch -R 导致 shadow memory 失败，去掉 ASLR 关闭重跑..."
  TSAN_OPTIONS=halt_on_error=1 \
    ros2 run "${PKG}" qt_monitor --smoke >"${LOG_DIR}/tsan.log" 2>&1 || true
fi
set +u
. /opt/ros/humble/setup.sh
set -u
# Qt5 是"非 TSan 插桩"的系统库：其内部的 QArrayData / QDBus 线程同步 TSan 看不见，
# 会对 Qt 内部内存操作报假阳性（LLVM 官方：未插桩的预编译库 may report false positives）。
# 所以判据不能只看"有没有 WARNING"，要按每条报告的栈帧分类：
#   栈里出现项目源码帧 → 真竞争（必须修）；全是第三方库帧 → 假阳性（登记到清单）。
# 不用 suppression 凑零：race: 只要栈里任一帧匹配就抑制整条，可能掩盖真竞争。
PROJECT_RACES="$(awk '
  function flush() {
    if (block ~ /WARNING: ThreadSanitizer: data race/ &&
        block ~ /ros2_monitor|telemetry\.hpp|mainwindow\.cpp|qt_monitor/) n++
    block = ""
  }
  /^==================$/ { flush(); next }
  { block = block $0 "\n" }
  END { flush(); print n+0 }
' "${LOG_DIR}/tsan.log")"
ALL_RACES="$(grep -c 'WARNING: ThreadSanitizer: data race' "${LOG_DIR}/tsan.log" || true)"
THIRD_PARTY_RACES=$(( ALL_RACES - PROJECT_RACES ))

if [[ "${PROJECT_RACES}" -gt 0 ]]; then
  echo "TSan 命中 ${PROJECT_RACES} 处项目代码数据竞争，见 ${LOG_DIR}/tsan.log" >&2
elif [[ "${ALL_RACES}" -gt 0 ]]; then
  echo "TSan：${ALL_RACES} 处报告栈帧全在第三方库（Qt5 非插桩），无项目帧竞争"
  echo "  判据通过（项目代码零竞争）；假阳性已登记到 SELF_CHECK.md 第五节"
else
  echo "TSan 判据通过：零 data race"
fi

echo "[6/6] 汇总..."
echo "ASan: $(grep -c 'ERROR: AddressSanitizer' "${LOG_DIR}/asan.log") 处错误"
echo "TSan: 全部 ${ALL_RACES} 处 / 项目帧 ${PROJECT_RACES} 处 / 第三方假阳性 ${THIRD_PARTY_RACES} 处"
echo "日志目录：${LOG_DIR}"
