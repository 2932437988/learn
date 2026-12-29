#!/usr/bin/env bash
# W08-D5 自查脚本：ASan / TSan / valgrind 全绿，对齐打卡表 D5 任务③
# 运行：cd ~/yyx/W08-D5 && chmod +x run_sanitizers.sh && ./run_sanitizers.sh
set -u

CXX="${CXX:-g++}"
STD="-std=c++17 -O1 -g -fno-omit-frame-pointer -pthread -lrt"
GTEST_LIBS="-lgtest -lgtest_main"

echo "=== [1/3] ASan ==="
$CXX $STD -fsanitize=address w08_tests.cpp -o w08_tests_asan $GTEST_LIBS || exit 1
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" ./w08_tests_asan > /tmp/w08_asan.log 2>&1
asan_exit=$?
grep -E "ERROR: AddressSanitizer|ERROR: LeakSanitizer|Direct leak|Indirect leak" /tmp/w08_asan.log
echo "ASAN: exit=$asan_exit (0=green, log=/tmp/w08_asan.log)"

echo "=== [2/3] TSan ==="
$CXX $STD -fsanitize=thread w08_tests.cpp -o w08_tests_tsan $GTEST_LIBS || exit 1
# 先试 setarch -R（Linux 6.6+ 内核 vm.mmap_rnd_bits=32 与 TSan 影子内存冲突），
# 若报 can not mmap the shadow memory 再去掉 setarch 重跑，以日志判据为准（W06-D4 纪律）
TSAN_OPTIONS="exitcode=66 halt_on_error=1" setarch "$(uname -m)" -R ./w08_tests_tsan > /tmp/w08_tsan.log 2>&1
tsan_exit=$?
if grep -q "can not mmap the shadow memory" /tmp/w08_tsan.log; then
  echo "TSAN: setarch -R 触发 shadow memory 冲突，去掉 setarch 重跑"
  TSAN_OPTIONS="exitcode=66 halt_on_error=1" ./w08_tests_tsan > /tmp/w08_tsan.log 2>&1
  tsan_exit=$?
fi
grep -E "WARNING: ThreadSanitizer: data race|FATAL: ThreadSanitizer" /tmp/w08_tsan.log
echo "TSAN: exit=$tsan_exit (0=green, 66=check log, log=/tmp/w08_tsan.log)"

echo "=== [3/3] valgrind ==="
vg_exit="SKIP"
if ! command -v valgrind >/dev/null 2>&1; then
  echo "VALGRIND: SKIP (valgrind 未安装，sudo apt install -y valgrind)"
else
  $CXX $STD w08_tests.cpp -o w08_tests_vg $GTEST_LIBS || exit 1
  valgrind --error-exitcode=99 --leak-check=full --show-leak-kinds=definite,indirect ./w08_tests_vg > /tmp/w08_vg.log 2>&1
  vg_exit=$?
  grep -E "ERROR SUMMARY|definitely lost|indirectly lost" /tmp/w08_vg.log
  if [ "$vg_exit" -ne 0 ]; then
    echo "VALGRIND: exit=$vg_exit，日志尾部（用于定位）："
    tail -n 25 /tmp/w08_vg.log
  fi
  echo "VALGRIND: exit=$vg_exit (0=green, 99=valgrind error, log=/tmp/w08_vg.log)"
fi

echo "=== RESULT ==="
echo "ASAN=$asan_exit TSAN=$tsan_exit VALGRIND=$vg_exit"
