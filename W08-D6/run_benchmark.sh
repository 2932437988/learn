#!/usr/bin/env bash
# W08-D6 一键重复运行 benchmark 脚手架：编译 + 跑 3 轮 + 输出原始 csv
# 运行：cd ~/yyx/W08-D6 && chmod +x run_benchmark.sh && ./run_benchmark.sh
# 判据：三轮均 RESULT: bench_ok=1 exit=0，bench/run1.csv~run3.csv 各 10001 行（含表头）
set -eu
cd "$(dirname "$0")"
mkdir -p bench

g++ -std=c++17 -O2 -Wall -Wextra benchmark.cpp -o benchmark -lrt

for round in 1 2 3; do
  echo "=== round $round ==="
  ./benchmark --frames=10000 --warmup=500 --payload=4096 --output="bench/run${round}.csv"
done

echo "=== csv lines (含表头，应各为 10001) ==="
wc -l bench/run1.csv bench/run2.csv bench/run3.csv