#!/usr/bin/env python3
"""
Host-side plotting script for QNX Real-Time Jitter Probe.

Reads one or two result CSVs (plain and/or pi) and generates three PNG plots:
  (a) <prefix>_timeseries.png  — latency time-series / scatter per message seq
  (b) <prefix>_cdf.png         — latency histogram + empirical CDF comparison
  (c) <prefix>_summary.png     — grouped bar chart of p50 / p95 / p99 / max

Compatible with Python 3.12 + matplotlib 3.6.3 (headless Agg backend).
Saves under docs/ by default and prints the generated output file paths.
"""

from __future__ import annotations

import argparse
import csv
import math
import sys
from pathlib import Path
from typing import Any

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


REQUIRED_CSV_HEADER = ["seq", "latency_cycles", "latency_us"]

COLOR_PLAIN = "#D62728"   # crimson red for unprotected priority inversion
COLOR_PI = "#1F77B4"      # steel blue for priority inheritance fix
COLOR_DEADLINE = "#2C3E50"

TCG_FOOTNOTE = (
    "QNX 8.0 on QEMU 8.2.2 TCG (no KVM) — relative plain-vs-PI comparison only; "
    "no absolute real-time guarantees."
)


def percentile_sorted(sorted_vals: list[float], p: float) -> float:
    """Linear-interpolation percentile matching jitter_probe.c."""
    n = len(sorted_vals)
    if n == 0:
        return 0.0
    if n == 1:
        return sorted_vals[0]
    idx = (p / 100.0) * (n - 1)
    lo = int(idx)
    hi = min(lo + 1, n - 1)
    frac = idx - lo
    return sorted_vals[lo] + frac * (sorted_vals[hi] - sorted_vals[lo])


def load_csv(path: Path, deadline_us: float) -> dict[str, Any]:
    """Load and validate a jitter_probe CSV file."""
    if not path.is_file():
        raise FileNotFoundError(f"CSV file not found: {path}")

    raw_lines = path.read_text(encoding="utf-8").splitlines()
    data_lines = [ln for ln in raw_lines if ln.strip() and not ln.lstrip().startswith("#")]
    if not data_lines:
        raise ValueError(f"{path}: CSV file is empty")

    reader = csv.reader(data_lines)
    header = [col.strip() for col in next(reader)]
    if header != REQUIRED_CSV_HEADER:
        raise ValueError(
            f"{path}: invalid CSV header {header!r}; expected {REQUIRED_CSV_HEADER!r}"
        )

    seqs: list[int] = []
    latencies: list[float] = []
    for row_idx, row in enumerate(reader, start=2):
        if len(row) != 3:
            raise ValueError(f"{path}: line {row_idx} has {len(row)} columns (expected 3)")
        try:
            seq = int(row[0].strip())
            cycles = int(row[1].strip())
            lat_us = float(row[2].strip())
        except ValueError as exc:
            raise ValueError(f"{path}: line {row_idx} invalid numeric value: {row!r}") from exc
        if seq < 0 or cycles < 0 or not (math.isfinite(lat_us) and lat_us >= 0.0):
            raise ValueError(f"{path}: line {row_idx} out-of-range value: {row!r}")
        seqs.append(seq)
        latencies.append(lat_us)

    if not latencies:
        raise ValueError(f"{path}: CSV has no sample rows")

    sorted_lat = sorted(latencies)
    n = len(sorted_lat)
    misses = sum(1 for v in latencies if v > deadline_us)

    return {
        "path": str(path),
        "seqs": seqs,
        "latencies": latencies,
        "sorted": sorted_lat,
        "count": n,
        "misses": misses,
        "miss_rate_pct": (100.0 * misses) / n,
        "min_us": sorted_lat[0],
        "mean_us": sum(latencies) / n,
        "p50_us": percentile_sorted(sorted_lat, 50.0),
        "p95_us": percentile_sorted(sorted_lat, 95.0),
        "p99_us": percentile_sorted(sorted_lat, 99.0),
        "max_us": sorted_lat[-1],
    }


def _apply_footnotes(fig: Any, is_synthetic: bool) -> None:
    """Stamp the honest QEMU TCG caveat footnote (and optional synthetic banner)."""
    fig.text(
        0.5,
        0.012,
        TCG_FOOTNOTE,
        ha="center",
        va="bottom",
        fontsize=8.0,
        style="italic",
        color="#555555",
    )
    if is_synthetic:
        fig.text(
            0.5,
            0.055,
            "SYNTHETIC TEST DATA — FOR PIPELINE VERIFICATION ONLY (NOT REAL QNX MEASUREMENTS)",
            ha="center",
            va="bottom",
            fontsize=8.5,
            fontweight="bold",
            color="#B03A2E",
            bbox={"boxstyle": "round,pad=0.25", "facecolor": "#FDEDEC", "edgecolor": "#E6B0AA"},
        )


def plot_timeseries(
    datasets: list[tuple[str, str, dict[str, Any]]],
    deadline_us: float,
    out_path: Path,
    dpi: int,
    is_synthetic: bool,
) -> Path:
    """(a) Latency time-series / scatter plot."""
    fig, ax = plt.subplots(figsize=(10.5, 4.8))

    for label, color, data in datasets:
        ax.scatter(
            data["seqs"],
            data["latencies"],
            s=10,
            alpha=0.65,
            color=color,
            edgecolors="none",
            label=(
                f"{label}  (p50={data['p50_us']:.1f} us, p99={data['p99_us']:.1f} us, "
                f"misses={data['misses']}/{data['count']})"
            ),
        )

    ax.axhline(
        deadline_us,
        color=COLOR_DEADLINE,
        linestyle="--",
        linewidth=1.4,
        label=f"Deadline ({deadline_us:.0f} us)",
    )

    ax.set_title("QNX Real-Time Jitter Probe — Per-Message Wakeup Latency", fontsize=12, fontweight="bold")
    ax.set_xlabel("Message Sequence Number (seq)", fontsize=10)
    ax.set_ylabel("Latency (microseconds)", fontsize=10)
    ax.grid(True, linestyle=":", alpha=0.5)
    ax.legend(loc="upper right", fontsize=8.5, frameon=True)
    max_y = max(max(d["max_us"] for _, _, d in datasets), deadline_us)
    ax.set_ylim(0, max_y * 1.18)

    fig.tight_layout(rect=(0.0, 0.11 if is_synthetic else 0.055, 1.0, 1.0))
    _apply_footnotes(fig, is_synthetic)
    fig.savefig(out_path, dpi=dpi)
    plt.close(fig)
    return out_path


def plot_histogram_and_cdf(
    datasets: list[tuple[str, str, dict[str, Any]]],
    deadline_us: float,
    out_path: Path,
    dpi: int,
    is_synthetic: bool,
) -> Path:
    """(b) Side-by-side latency histogram and empirical CDF comparison."""
    fig, (ax_hist, ax_cdf) = plt.subplots(1, 2, figsize=(11.5, 4.8))

    all_vals = [v for _, _, d in datasets for v in d["latencies"]]
    x_max = max(max(all_vals), deadline_us) * 1.05
    bin_count = 45
    bins = [i * (x_max / bin_count) for i in range(bin_count + 1)]

    # Left panel: Histogram
    for label, color, data in datasets:
        ax_hist.hist(
            data["latencies"],
            bins=bins,
            alpha=0.55,
            color=color,
            edgecolor=color,
            linewidth=0.6,
            label=label,
        )
    ax_hist.axvline(
        deadline_us,
        color=COLOR_DEADLINE,
        linestyle="--",
        linewidth=1.4,
        label=f"Deadline ({deadline_us:.0f} us)",
    )
    ax_hist.set_title("Latency Distribution (Histogram)", fontsize=11, fontweight="bold")
    ax_hist.set_xlabel("Latency (microseconds)", fontsize=10)
    ax_hist.set_ylabel("Sample Count", fontsize=10)
    ax_hist.grid(True, linestyle=":", alpha=0.5)
    ax_hist.legend(loc="upper right", fontsize=8.5, frameon=True)

    # Right panel: Empirical CDF
    for label, color, data in datasets:
        svals = data["sorted"]
        n = len(svals)
        ys = [(i + 1) / n for i in range(n)]
        ax_cdf.plot(svals, ys, color=color, linewidth=2.0, label=f"{label} (p99={data['p99_us']:.1f} us)")
        ax_cdf.scatter([data["p99_us"]], [0.99], color=color, s=28, zorder=5)

    ax_cdf.axvline(
        deadline_us,
        color=COLOR_DEADLINE,
        linestyle="--",
        linewidth=1.4,
        label=f"Deadline ({deadline_us:.0f} us)",
    )
    ax_cdf.axhline(0.99, color="#7F8C8D", linestyle=":", linewidth=1.0, label="p99 (0.99)")
    ax_cdf.set_title("Empirical CDF", fontsize=11, fontweight="bold")
    ax_cdf.set_xlabel("Latency (microseconds)", fontsize=10)
    ax_cdf.set_ylabel("Cumulative Fraction of Messages", fontsize=10)
    ax_cdf.set_ylim(0.0, 1.03)
    ax_cdf.set_xlim(left=0)
    ax_cdf.grid(True, linestyle=":", alpha=0.5)
    ax_cdf.legend(loc="lower right", fontsize=8.5, frameon=True)

    fig.suptitle(
        "QNX Real-Time Jitter Probe — Latency Distribution & Tail Behavior",
        fontsize=12.5,
        fontweight="bold",
        y=0.98,
    )
    fig.tight_layout(rect=(0.0, 0.11 if is_synthetic else 0.055, 1.0, 0.94))
    _apply_footnotes(fig, is_synthetic)
    fig.savefig(out_path, dpi=dpi)
    plt.close(fig)
    return out_path


def plot_summary_bars(
    datasets: list[tuple[str, str, dict[str, Any]]],
    deadline_us: float,
    out_path: Path,
    dpi: int,
    is_synthetic: bool,
) -> Path:
    """(c) Grouped summary bar chart of p50 / p95 / p99 / max."""
    metrics = [("p50", "p50_us"), ("p95", "p95_us"), ("p99", "p99_us"), ("max", "max_us")]
    x_positions = list(range(len(metrics)))

    fig, ax = plt.subplots(figsize=(9.0, 5.0))
    n_series = len(datasets)
    bar_width = 0.36 if n_series == 2 else 0.50

    max_height = deadline_us
    for idx, (label, color, data) in enumerate(datasets):
        vals = [data[key] for _, key in metrics]
        max_height = max(max_height, max(vals))
        offset = (idx - (n_series - 1) / 2.0) * bar_width
        xs = [x + offset for x in x_positions]
        bars = ax.bar(
            xs,
            vals,
            width=bar_width,
            color=color,
            alpha=0.88,
            edgecolor="#222222",
            linewidth=0.6,
            label=f"{label} (misses: {data['misses']}/{data['count']}, {data['miss_rate_pct']:.1f}%)",
        )
        for bar, val in zip(bars, vals):
            ax.text(
                bar.get_x() + bar.get_width() / 2.0,
                val + max_height * 0.015,
                f"{val:.0f}",
                ha="center",
                va="bottom",
                fontsize=8.5,
                fontweight="bold",
            )

    ax.axhline(
        deadline_us,
        color=COLOR_DEADLINE,
        linestyle="--",
        linewidth=1.4,
        label=f"Deadline ({deadline_us:.0f} us)",
    )

    ax.set_xticks(x_positions)
    ax.set_xticklabels([m[0] for m in metrics], fontsize=10.5, fontweight="bold")
    ax.set_ylabel("Latency (microseconds)", fontsize=10)
    ax.set_ylim(0, max_height * 1.18)
    ax.set_title(
        "QNX Real-Time Jitter Probe — Percentile & Worst-Case Latency Summary",
        fontsize=12,
        fontweight="bold",
    )
    ax.grid(True, axis="y", linestyle=":", alpha=0.5)
    ax.legend(loc="upper left", fontsize=8.5, frameon=True)

    fig.tight_layout(rect=(0.0, 0.11 if is_synthetic else 0.055, 1.0, 1.0))
    _apply_footnotes(fig, is_synthetic)
    fig.savefig(out_path, dpi=dpi)
    plt.close(fig)
    return out_path


def build_parser() -> argparse.ArgumentParser:
    default_docs = Path(__file__).resolve().parent.parent / "docs"
    parser = argparse.ArgumentParser(
        description=(
            "Generate PNG plots (time-series, histogram+CDF, summary bars) "
            "from one or two QNX Real-Time Jitter Probe CSV files."
        )
    )
    parser.add_argument(
        "files",
        nargs="*",
        help="1 CSV file, or 2 CSV files: <plain.csv> <pi.csv>",
    )
    parser.add_argument("--plain", metavar="CSV", help="Plain-mode CSV file")
    parser.add_argument("--pi", metavar="CSV", help="PI-mode CSV file")
    parser.add_argument(
        "--deadline",
        type=float,
        default=1000.0,
        help="Latency deadline in microseconds [default: 1000]",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=default_docs,
        help=f"Output directory for PNG plots [default: {default_docs}]",
    )
    parser.add_argument(
        "--prefix",
        default="jitter",
        help="Filename prefix for generated PNGs [default: jitter]",
    )
    parser.add_argument(
        "--dpi",
        type=int,
        default=150,
        help="Output image DPI [default: 150]",
    )
    parser.add_argument(
        "--synthetic",
        action="store_true",
        help="Stamp SYNTHETIC TEST DATA banner on plots (also auto-enabled if path contains 'synthetic')",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.deadline <= 0:
        parser.error("--deadline must be > 0")
    if args.dpi < 50:
        parser.error("--dpi must be >= 50")

    plain_path: Path | None = Path(args.plain) if args.plain else None
    pi_path: Path | None = Path(args.pi) if args.pi else None

    if plain_path or pi_path:
        if args.files:
            parser.error("Do not mix positional CSV arguments with --plain/--pi")
    else:
        if len(args.files) == 1:
            p = Path(args.files[0])
            if "pi" in p.stem.lower() and "plain" not in p.stem.lower():
                pi_path = p
            else:
                plain_path = p
        elif len(args.files) == 2:
            plain_path = Path(args.files[0])
            pi_path = Path(args.files[1])
        else:
            parser.error("Provide 1 CSV file, or 2 CSV files (<plain.csv> <pi.csv>), or --plain/--pi")

    datasets: list[tuple[str, str, dict[str, Any]]] = []
    input_paths: list[Path] = []
    try:
        if plain_path is not None:
            datasets.append(("Plain (PTHREAD_PRIO_NONE)", COLOR_PLAIN, load_csv(plain_path, args.deadline)))
            input_paths.append(plain_path)
        if pi_path is not None:
            datasets.append(("PI (PTHREAD_PRIO_INHERIT)", COLOR_PI, load_csv(pi_path, args.deadline)))
            input_paths.append(pi_path)
    except (FileNotFoundError, ValueError) as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1

    is_synthetic = args.synthetic or any("synthetic" in str(p).lower() for p in input_paths)
    args.out_dir.mkdir(parents=True, exist_ok=True)

    p_ts = plot_timeseries(
        datasets,
        args.deadline,
        args.out_dir / f"{args.prefix}_timeseries.png",
        args.dpi,
        is_synthetic,
    )
    p_cdf = plot_histogram_and_cdf(
        datasets,
        args.deadline,
        args.out_dir / f"{args.prefix}_cdf.png",
        args.dpi,
        is_synthetic,
    )
    p_sum = plot_summary_bars(
        datasets,
        args.deadline,
        args.out_dir / f"{args.prefix}_summary.png",
        args.dpi,
        is_synthetic,
    )

    print(f"Generated plots (synthetic={is_synthetic}):")
    print(f"  {p_ts}")
    print(f"  {p_cdf}")
    print(f"  {p_sum}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
