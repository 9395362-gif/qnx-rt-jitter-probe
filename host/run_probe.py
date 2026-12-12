#!/usr/bin/env python3
"""
Host-side validator and summary runner for QNX Real-Time Jitter Probe.

Reads one or two guest result files (CSV per-sample output or single-line JSON
summary from jitter_probe), validates schema and invariants, and prints a clean
summary table (or side-by-side plain vs pi comparison table).

Pure Python 3 standard library; no network access.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from pathlib import Path
from typing import Any


REQUIRED_CSV_HEADER = ["seq", "latency_cycles", "latency_us"]
REQUIRED_JSON_FIELDS = [
    "total_messages",
    "deadline_misses",
    "mean_us",
    "p50_us",
    "p95_us",
    "p99_us",
    "max_us",
]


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


def _is_finite_nonneg(val: Any) -> bool:
    if isinstance(val, bool) or not isinstance(val, (int, float)):
        return False
    return math.isfinite(val) and val >= 0.0


def parse_and_validate_csv(
    lines: list[str], source_name: str, deadline_us: float
) -> tuple[dict[str, Any], list[str]]:
    """Parse and validate a jitter_probe CSV file."""
    warnings: list[str] = []
    # Strip empty lines and optional comment lines (e.g. '# SYNTHETIC ...')
    data_lines = [ln for ln in lines if ln.strip() and not ln.lstrip().startswith("#")]
    if not data_lines:
        raise ValueError(f"{source_name}: file is empty")

    reader = csv.reader(data_lines)
    header = [col.strip() for col in next(reader)]
    if header != REQUIRED_CSV_HEADER:
        raise ValueError(
            f"{source_name}: invalid CSV header {header!r}; "
            f"expected {REQUIRED_CSV_HEADER!r}"
        )

    latencies: list[float] = []
    seen_seqs: set[int] = set()
    prev_seq = -1
    non_monotonic = False
    duplicates = 0

    for row_idx, row in enumerate(reader, start=2):
        if len(row) != 3:
            raise ValueError(
                f"{source_name}: line {row_idx} has {len(row)} columns (expected 3)"
            )
        try:
            seq = int(row[0].strip())
            cycles = int(row[1].strip())
            lat_us = float(row[2].strip())
        except ValueError as exc:
            raise ValueError(
                f"{source_name}: line {row_idx} contains non-numeric value: {row!r}"
            ) from exc

        if seq < 0:
            raise ValueError(f"{source_name}: line {row_idx} has negative seq={seq}")
        if cycles < 0:
            raise ValueError(
                f"{source_name}: line {row_idx} has negative latency_cycles={cycles}"
            )
        if not (math.isfinite(lat_us) and lat_us >= 0.0):
            raise ValueError(
                f"{source_name}: line {row_idx} has invalid latency_us={lat_us}"
            )

        if seq in seen_seqs:
            duplicates += 1
        seen_seqs.add(seq)
        if seq <= prev_seq:
            non_monotonic = True
        prev_seq = seq
        latencies.append(lat_us)

    if not latencies:
        raise ValueError(f"{source_name}: CSV contains header but 0 data rows")

    if duplicates > 0:
        warnings.append(f"{source_name}: {duplicates} duplicate seq values detected")
    if non_monotonic:
        warnings.append(f"{source_name}: seq values are not strictly increasing")

    sorted_lat = sorted(latencies)
    n = len(sorted_lat)
    misses = sum(1 for v in latencies if v > deadline_us)
    mode_guess = _infer_mode_from_name(source_name)

    summary = {
        "source": source_name,
        "format": "csv",
        "mode": mode_guess,
        "total_messages": n,
        "deadline_us": float(deadline_us),
        "deadline_misses": misses,
        "miss_rate_pct": (100.0 * misses) / n,
        "min_us": sorted_lat[0],
        "mean_us": sum(latencies) / n,
        "p50_us": percentile_sorted(sorted_lat, 50.0),
        "p95_us": percentile_sorted(sorted_lat, 95.0),
        "p99_us": percentile_sorted(sorted_lat, 99.0),
        "max_us": sorted_lat[-1],
    }
    return summary, warnings


def parse_and_validate_json(
    text: str, source_name: str, deadline_override: float | None
) -> tuple[dict[str, Any], list[str]]:
    """Parse and validate a jitter_probe JSON summary (or log containing one)."""
    warnings: list[str] = []
    obj: dict[str, Any] | None = None

    stripped = text.strip()
    if stripped.startswith("{"):
        try:
            parsed = json.loads(stripped)
            if isinstance(parsed, dict):
                obj = parsed
        except json.JSONDecodeError:
            obj = None

    if obj is None:
        # Scan lines for a single-line JSON object (e.g. pasted terminal output).
        for line in text.splitlines():
            cand = line.strip()
            if cand.startswith("{") and cand.endswith("}"):
                try:
                    parsed = json.loads(cand)
                    if isinstance(parsed, dict) and "total_messages" in parsed:
                        obj = parsed
                        break
                except json.JSONDecodeError:
                    continue

    if obj is None:
        raise ValueError(f"{source_name}: could not parse JSON summary object")

    for field in REQUIRED_JSON_FIELDS:
        if field not in obj:
            raise ValueError(f"{source_name}: missing required JSON field '{field}'")

    total = obj["total_messages"]
    misses = obj["deadline_misses"]
    if isinstance(total, bool) or not isinstance(total, int) or total <= 0:
        raise ValueError(f"{source_name}: total_messages must be a positive int")
    if isinstance(misses, bool) or not isinstance(misses, int) or not (0 <= misses <= total):
        raise ValueError(
            f"{source_name}: deadline_misses ({misses}) must satisfy 0 <= misses <= {total}"
        )

    for k in ("mean_us", "p50_us", "p95_us", "p99_us", "max_us"):
        if not _is_finite_nonneg(obj[k]):
            raise ValueError(f"{source_name}: field '{k}' must be a finite non-negative number")

    min_us = obj.get("min_us")
    if min_us is not None and not _is_finite_nonneg(min_us):
        raise ValueError(f"{source_name}: field 'min_us' must be a finite non-negative number")

    # Monotonicity invariant: min <= p50 <= p95 <= p99 <= max (allow tiny rounding eps)
    eps = 1e-3
    p50, p95, p99, max_us = (
        float(obj["p50_us"]),
        float(obj["p95_us"]),
        float(obj["p99_us"]),
        float(obj["max_us"]),
    )
    if p50 > p95 + eps or p95 > p99 + eps or p99 > max_us + eps:
        raise ValueError(
            f"{source_name}: percentile monotonicity violated "
            f"(p50={p50}, p95={p95}, p99={p99}, max={max_us})"
        )
    if min_us is not None and float(min_us) > p50 + eps:
        raise ValueError(
            f"{source_name}: min_us ({min_us}) exceeds p50_us ({p50})"
        )

    deadline_us = (
        float(deadline_override)
        if deadline_override is not None
        else float(obj.get("deadline_us", 1000.0))
    )
    if deadline_override is not None and "deadline_us" in obj:
        if abs(float(obj["deadline_us"]) - deadline_override) > 1e-6:
            warnings.append(
                f"{source_name}: --deadline ({deadline_override} us) differs from "
                f"JSON deadline_us ({obj['deadline_us']} us); JSON miss count kept as recorded"
            )

    summary = {
        "source": source_name,
        "format": "json",
        "mode": str(obj.get("mode", _infer_mode_from_name(source_name))),
        "total_messages": total,
        "deadline_us": deadline_us,
        "deadline_misses": misses,
        "miss_rate_pct": (100.0 * misses) / total,
        "min_us": float(min_us) if min_us is not None else None,
        "mean_us": float(obj["mean_us"]),
        "p50_us": p50,
        "p95_us": p95,
        "p99_us": p99,
        "max_us": max_us,
    }
    if "cycles_per_sec" in obj:
        summary["cycles_per_sec"] = obj["cycles_per_sec"]
    return summary, warnings


def _infer_mode_from_name(name: str) -> str:
    lower = name.lower()
    if "plain" in lower:
        return "plain"
    if "_pi" in lower or "-pi" in lower or "/pi" in lower or lower.startswith("pi"):
        return "pi"
    return "unknown"


def load_result(
    path_str: str, deadline_us: float, deadline_explicit: bool
) -> tuple[dict[str, Any], list[str]]:
    """Load and validate a CSV or JSON result file (or '-' for stdin)."""
    if path_str == "-":
        text = sys.stdin.read()
        source_name = "<stdin>"
    else:
        path = Path(path_str)
        if not path.is_file():
            raise FileNotFoundError(f"Result file not found: {path}")
        text = path.read_text(encoding="utf-8")
        source_name = str(path)

    non_empty = [ln.strip() for ln in text.splitlines() if ln.strip() and not ln.lstrip().startswith("#")]
    if not non_empty:
        raise ValueError(f"{source_name}: input is empty")

    # Auto-detect CSV vs JSON
    first = non_empty[0]
    if first.startswith("seq,") or (path_str.lower().endswith(".csv") and not first.startswith("{")):
        return parse_and_validate_csv(text.splitlines(), source_name, deadline_us)
    return parse_and_validate_json(
        text, source_name, deadline_us if deadline_explicit else None
    )


def _fmt_opt_us(val: float | None) -> str:
    return "n/a" if val is None else f"{val:,.2f}"


def print_single_table(res: dict[str, Any]) -> None:
    rows = [
        ("Source", res["source"]),
        ("Format / Mode", f"{res['format']} / {res['mode']}"),
        ("Total Messages", f"{res['total_messages']:,}"),
        ("Deadline (us)", f"{res['deadline_us']:,.2f}"),
        ("Deadline Misses", f"{res['deadline_misses']:,} ({res['miss_rate_pct']:.2f}%)"),
        ("Min Latency (us)", _fmt_opt_us(res["min_us"])),
        ("Mean Latency (us)", f"{res['mean_us']:,.2f}"),
        ("p50 Latency (us)", f"{res['p50_us']:,.2f}"),
        ("p95 Latency (us)", f"{res['p95_us']:,.2f}"),
        ("p99 Latency (us)", f"{res['p99_us']:,.2f}"),
        ("Max Latency (us)", f"{res['max_us']:,.2f}"),
    ]
    w_k = max(len(k) for k, _ in rows)
    w_v = max(len(v) for _, v in rows)
    sep = f"+-{'-' * w_k}-+-{'-' * w_v}-+"
    print(sep)
    print(f"| {'Metric'.ljust(w_k)} | {'Value'.ljust(w_v)} |")
    print(sep)
    for k, v in rows:
        print(f"| {k.ljust(w_k)} | {v.rjust(w_v)} |")
    print(sep)


def _fmt_delta_us(plain_v: float | None, pi_v: float | None) -> str:
    if plain_v is None or pi_v is None:
        return "n/a"
    diff = pi_v - plain_v
    if pi_v > 0:
        ratio = plain_v / pi_v
        return f"{diff:+,.2f} us ({ratio:.2f}x)"
    return f"{diff:+,.2f} us"


def print_comparison_table(plain: dict[str, Any], pi: dict[str, Any]) -> None:
    miss_diff = pi["deadline_misses"] - plain["deadline_misses"]
    rate_diff = pi["miss_rate_pct"] - plain["miss_rate_pct"]

    rows = [
        ("Total Messages", f"{plain['total_messages']:,}", f"{pi['total_messages']:,}", f"{pi['total_messages'] - plain['total_messages']:+,}"),
        ("Deadline (us)", f"{plain['deadline_us']:,.2f}", f"{pi['deadline_us']:,.2f}", "-"),
        ("Deadline Misses", f"{plain['deadline_misses']:,}", f"{pi['deadline_misses']:,}", f"{miss_diff:+,}"),
        ("Miss Rate (%)", f"{plain['miss_rate_pct']:.2f}%", f"{pi['miss_rate_pct']:.2f}%", f"{rate_diff:+.2f} pp"),
        ("Min Latency (us)", _fmt_opt_us(plain["min_us"]), _fmt_opt_us(pi["min_us"]), _fmt_delta_us(plain["min_us"], pi["min_us"])),
        ("Mean Latency (us)", f"{plain['mean_us']:,.2f}", f"{pi['mean_us']:,.2f}", _fmt_delta_us(plain["mean_us"], pi["mean_us"])),
        ("p50 Latency (us)", f"{plain['p50_us']:,.2f}", f"{pi['p50_us']:,.2f}", _fmt_delta_us(plain["p50_us"], pi["p50_us"])),
        ("p95 Latency (us)", f"{plain['p95_us']:,.2f}", f"{pi['p95_us']:,.2f}", _fmt_delta_us(plain["p95_us"], pi["p95_us"])),
        ("p99 Latency (us)", f"{plain['p99_us']:,.2f}", f"{pi['p99_us']:,.2f}", _fmt_delta_us(plain["p99_us"], pi["p99_us"])),
        ("Max Latency (us)", f"{plain['max_us']:,.2f}", f"{pi['max_us']:,.2f}", _fmt_delta_us(plain["max_us"], pi["max_us"])),
    ]

    headers = ("Metric", "Plain (no PI)", "PI (PRIO_INHERIT)", "Delta (PI - Plain)")
    widths = [
        max(len(headers[i]), max(len(r[i]) for r in rows))
        for i in range(4)
    ]
    sep = "+" + "+".join("-" * (w + 2) for w in widths) + "+"
    print(f"Plain source : {plain['source']} ({plain['format']})")
    print(f"PI source    : {pi['source']} ({pi['format']})")
    print(sep)
    print(
        f"| {headers[0].ljust(widths[0])} | {headers[1].rjust(widths[1])} "
        f"| {headers[2].rjust(widths[2])} | {headers[3].rjust(widths[3])} |"
    )
    print(sep)
    for r in rows:
        print(
            f"| {r[0].ljust(widths[0])} | {r[1].rjust(widths[1])} "
            f"| {r[2].rjust(widths[2])} | {r[3].rjust(widths[3])} |"
        )
    print(sep)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Validate QNX Real-Time Jitter Probe CSV/JSON results and print a "
            "summary table (single file, or plain vs pi side-by-side)."
        )
    )
    parser.add_argument(
        "files",
        nargs="*",
        help="1 result file (CSV/JSON or '-' for stdin), or 2 files: <plain> <pi>",
    )
    parser.add_argument(
        "--plain",
        metavar="PATH",
        help="Path to plain-mode (PTHREAD_PRIO_NONE) result CSV or JSON",
    )
    parser.add_argument(
        "--pi",
        metavar="PATH",
        help="Path to pi-mode (PTHREAD_PRIO_INHERIT) result CSV or JSON",
    )
    parser.add_argument(
        "--deadline",
        type=float,
        default=None,
        help="Latency deadline in microseconds for CSV miss calculation [default: 1000]",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="emit_json",
        help="Also print validated summary as JSON",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    deadline_explicit = args.deadline is not None
    deadline_us = args.deadline if deadline_explicit else 1000.0
    if deadline_us <= 0:
        parser.error("--deadline must be > 0")

    plain_path = args.plain
    pi_path = args.pi
    single_path: str | None = None

    if plain_path or pi_path:
        if args.files:
            parser.error("Do not mix positional file arguments with --plain/--pi")
        if plain_path and not pi_path:
            single_path = plain_path
        elif pi_path and not plain_path:
            single_path = pi_path
    else:
        if len(args.files) == 1:
            single_path = args.files[0]
        elif len(args.files) == 2:
            plain_path, pi_path = args.files
        else:
            parser.error("Provide 1 file (or '-' for stdin), or 2 files (<plain> <pi>), or --plain/--pi")

    try:
        if single_path is not None:
            res, warnings = load_result(single_path, deadline_us, deadline_explicit)
            print(f"[OK] Validated {res['source']} ({res['total_messages']} messages)")
            for w in warnings:
                print(f"[WARN] {w}", file=sys.stderr)
            if "synthetic" in single_path.lower():
                print("[NOTE] Input path indicates SYNTHETIC test data, not real QNX guest measurements.")
            print_single_table(res)
            if args.emit_json:
                print(json.dumps(res, indent=2))
        else:
            assert plain_path is not None and pi_path is not None
            plain_res, w_plain = load_result(plain_path, deadline_us, deadline_explicit)
            pi_res, w_pi = load_result(pi_path, deadline_us, deadline_explicit)
            print(
                f"[OK] Validated plain ({plain_res['total_messages']} msgs) "
                f"and pi ({pi_res['total_messages']} msgs)"
            )
            for w in w_plain + w_pi:
                print(f"[WARN] {w}", file=sys.stderr)
            if "synthetic" in plain_path.lower() or "synthetic" in pi_path.lower():
                print("[NOTE] Input path indicates SYNTHETIC test data, not real QNX guest measurements.")
            print_comparison_table(plain_res, pi_res)
            if args.emit_json:
                print(json.dumps({"plain": plain_res, "pi": pi_res}, indent=2))
    except (FileNotFoundError, ValueError) as exc:
        print(f"[ERROR] {exc}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
