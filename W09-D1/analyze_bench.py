#!/usr/bin/env python3
"""W09-D1 基准协议分析器：从原始 csv + meta 计算 P50/P99/P99.9/最大抖动/吞吐/CPU。

用法：
  python3 analyze_bench.py <目录> [--frames 10000]
  python3 analyze_bench.py ~/yyx/W08-D6/bench     # 兼容无 meta 的旧三轮，吞吐/CPU 输出 NA

输出：每轮指标表 + 5 轮汇总 + <目录>/summary.csv（含 AGGR 行）。
口径见 protocol.md v1.0：最近秩法分位数、最大抖动=max(latency_ns)、
吞吐=N*payload_size/wall_s、CPU=(user+sys)/wall_s、轮次离群用 P99 的 IQR 标记。
"""
import argparse
import csv
import math
import os
import re
import statistics
import sys

HEADER = ["frame", "latency_ns", "payload_size"]
OUT_HEADER = [
    "round", "csv", "count", "payload_size", "mean_ns", "min_ns",
    "p50_ns", "p99_ns", "p999_ns", "max_jitter_ns", "max_adj_ns",
    "throughput_mbps", "cpu_pct", "outlier",
]
CSV_RE = re.compile(r"^run(\d+)\.csv$")


def quantile_nearest_rank(sorted_vals, p):
    """最近秩法：idx = ceil(p*N) - 1（0-based），N>=1。"""
    n = len(sorted_vals)
    idx = max(0, min(n - 1, math.ceil(p * n) - 1))
    return sorted_vals[idx]


def load_meta(path):
    meta = {}
    if not os.path.isfile(path):
        return meta
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            meta[k.strip()] = v.strip()
    return meta


def analyze_csv(path, expected_frames):
    lat = []
    frames = []
    sizes = set()
    with open(path, newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        if reader.fieldnames != HEADER:
            raise ValueError("header mismatch: %s" % reader.fieldnames)
        for row in reader:
            frames.append(int(row["frame"]))
            lat.append(int(row["latency_ns"]))
            sizes.add(int(row["payload_size"]))
    if len(lat) != expected_frames:
        raise ValueError("rows=%d != frames=%d" % (len(lat), expected_frames))
    if frames != list(range(expected_frames)):
        raise ValueError("frame 序列不是 0..%d 连续递增" % (expected_frames - 1))
    if len(sizes) != 1:
        raise ValueError("payload_size 不恒定: %s" % sorted(sizes))
    if min(lat) <= 0:
        raise ValueError("存在 latency_ns<=0 的无效样本")
    vals = sorted(lat)
    max_adj = max((abs(lat[i] - lat[i - 1]) for i in range(1, len(lat))), default=0)
    return {
        "count": len(lat),
        "payload_size": next(iter(sizes)),
        "mean_ns": statistics.fmean(lat),
        "min_ns": vals[0],
        "p50_ns": quantile_nearest_rank(vals, 0.50),
        "p99_ns": quantile_nearest_rank(vals, 0.99),
        "p999_ns": quantile_nearest_rank(vals, 0.999),
        "max_jitter_ns": vals[-1],
        "max_adj_ns": max_adj,
    }


def derive_metrics(row, meta):
    """从 meta 的挂钟时间推导吞吐与 CPU；缺 meta 时输出 NA，不反推。"""
    if meta.get("status") != "ok":
        return None, None
    try:
        wall = float(meta["wall_s"])
        user = float(meta["cpu_user_s"])
        sys_s = float(meta["cpu_sys_s"])
    except (KeyError, ValueError):
        return None, None
    if wall <= 0:
        return None, None
    mbps = row["count"] * row["payload_size"] / wall / (1024 * 1024)
    cpu_pct = (user + sys_s) / wall * 100.0
    return mbps, cpu_pct


def iqr_outlier_indices(values):
    """5 轮 P99 的 IQR 离群标记；少于 4 轮不标记。"""
    if len(values) < 4:
        return set()
    s = sorted(values)
    q1 = quantile_nearest_rank(s, 0.25)
    q3 = quantile_nearest_rank(s, 0.75)
    iqr = q3 - q1
    lo, hi = q1 - 1.5 * iqr, q3 + 1.5 * iqr
    return {i for i, v in enumerate(values) if v < lo or v > hi}


def fmt(v, spec="%.2f"):
    return "NA" if v is None else (spec % v if isinstance(v, float) else str(v))


def main():
    ap = argparse.ArgumentParser(description="W09-D1 benchmark 协议分析器")
    ap.add_argument("directory", help="含 runN.csv 与可选 runN.meta 的目录")
    ap.add_argument("--frames", type=int, default=10000, help="每轮正式样本量（默认 10000）")
    args = ap.parse_args()
    if args.frames < 10000:
        print("frames 不得小于 10000（W09-D1 打卡判据）", file=sys.stderr)
        return 2

    entries = []
    for name in sorted(os.listdir(args.directory)):
        m = CSV_RE.match(name)
        if m:
            entries.append((int(m.group(1)), name))
    if not entries:
        print("未找到 runN.csv：%s" % args.directory, file=sys.stderr)
        return 2

    rows = []
    errors = []
    for rnd, name in entries:
        csv_path = os.path.join(args.directory, name)
        meta_path = os.path.join(args.directory, "run%d.meta" % rnd)
        meta = load_meta(meta_path)
        if meta and meta.get("status") != "ok":
            errors.append("run%d: meta status=%s" % (rnd, meta.get("status")))
            continue
        try:
            row = analyze_csv(csv_path, args.frames)
        except (ValueError, OSError) as exc:
            errors.append("run%d: %s" % (rnd, exc))
            continue
        mbps, cpu_pct = derive_metrics(row, meta)
        row.update({
            "round": rnd,
            "csv": name,
            "throughput_mbps": mbps,
            "cpu_pct": cpu_pct,
            "outlier": 0,
        })
        rows.append(row)

    outliers = iqr_outlier_indices([r["p99_ns"] for r in rows])
    for i, r in enumerate(rows):
        r["outlier"] = 1 if i in outliers else 0

    print("round csv          count payload mean_ns    min_ns    p50_ns    p99_ns   p999_ns  max_jitter max_adj  MB/s    CPU%   outlier meta")
    for r in rows:
        has_meta = "yes" if r["throughput_mbps"] is not None else "NA"
        print("%5d %-16s %5d %8d %9.2f %9d %9d %9d %9d %10d %8d %7s %6s %7d %s" % (
            r["round"], r["csv"], r["count"], r["payload_size"], r["mean_ns"],
            r["min_ns"], r["p50_ns"], r["p99_ns"], r["p999_ns"],
            r["max_jitter_ns"], r["max_adj_ns"],
            fmt(r["throughput_mbps"]), fmt(r["cpu_pct"]), r["outlier"], has_meta))

    if rows:
        agg = {}
        for key in ("mean_ns", "min_ns", "p50_ns", "p99_ns", "p999_ns",
                    "max_jitter_ns", "max_adj_ns"):
            vals = [r[key] for r in rows]
            agg[key] = statistics.median(vals)
        for key in ("throughput_mbps", "cpu_pct"):
            vals = [r[key] for r in rows if r[key] is not None]
            agg[key] = statistics.median(vals) if vals else None
        print("\nsummary (中位数, %d 轮; 离群轮=%s)" % (
            len(rows), ",".join(str(rows[i]["round"]) for i in sorted(outliers)) or "无"))
        print("  p50_ns=%s  p99_ns=%s  p999_ns=%s  max_jitter_ns=%s  max_adj_ns=%s" % (
            fmt(agg["p50_ns"], "%.0f"), fmt(agg["p99_ns"], "%.0f"),
            fmt(agg["p999_ns"], "%.0f"), fmt(agg["max_jitter_ns"], "%.0f"),
            fmt(agg["max_adj_ns"], "%.0f")))
        print("  throughput_mbps=%s  cpu_pct=%s" % (
            fmt(agg["throughput_mbps"]), fmt(agg["cpu_pct"])))

    out_csv = os.path.join(args.directory, "summary.csv")
    with open(out_csv, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(OUT_HEADER)
        for r in rows:
            w.writerow([r[k] if r[k] is not None else "" for k in OUT_HEADER])
        if rows:
            w.writerow(["AGGR", "summary.csv", len(rows), rows[0]["payload_size"],
                        "%.2f" % agg["mean_ns"], "%.0f" % agg["min_ns"],
                        "%.0f" % agg["p50_ns"], "%.0f" % agg["p99_ns"],
                        "%.0f" % agg["p999_ns"], "%.0f" % agg["max_jitter_ns"],
                        "%.0f" % agg["max_adj_ns"],
                        "" if agg["throughput_mbps"] is None else "%.2f" % agg["throughput_mbps"],
                        "" if agg["cpu_pct"] is None else "%.2f" % agg["cpu_pct"],
                        len(outliers)])
    print("\n写入 %s" % out_csv)

    for err in errors:
        print("数据完整性失败：" + err, file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())