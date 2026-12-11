#!/usr/bin/env python3
"""Remove fading-related frequency outliers and summarize WWV beat-note stability.

The input has no timestamps. Sample number therefore serves only as a position
in the recording, and drift rates cannot be expressed per unit of time.
"""

import argparse
import csv
import json
import os
import tempfile
from pathlib import Path

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view


def readFrequencies(path: Path) -> np.ndarray:
    with path.open(newline="", encoding="utf-8-sig") as stream:
        rows = list(csv.reader(stream))
    if len(rows) < 6 or rows[0][:2] != ["Measure Type", "Freq(C1)"] or rows[1][:2] != ["Units", "Hz"]:
        raise ValueError("Expected a Freq(C1) CSV with Hz units and five metadata rows")
    expected = int(rows[4][1])
    values = np.asarray([float(row[0]) for row in rows[5:] if row and row[0].strip()], dtype=float)
    if len(values) != expected or not np.isfinite(values).all():
        raise ValueError("Data count differs from CSV metadata, or readings are not finite")
    return values


def hampelMask(values: np.ndarray, window: int, sigma: float) -> np.ndarray:
    """Compare each point with a local median and robust local scale (MAD)."""
    if window < 3 or window % 2 != 1 or sigma <= 0:
        raise ValueError("window must be odd and >= 3; sigma must be positive")
    half = window // 2
    local = np.median(sliding_window_view(np.pad(values, half, mode="reflect"), window), axis=1)
    residual = np.abs(values - local)
    mad = np.median(sliding_window_view(np.pad(residual, half, mode="reflect"), window), axis=1)
    # A zero MAD indicates a nearly constant segment. Preserve exact matches.
    return residual <= sigma * 1.4826 * mad


def summarize(values: np.ndarray, kept: np.ndarray, blockSize: int) -> tuple[dict, np.ndarray, np.ndarray]:
    indices = []
    blockMedians = []
    for start in range(0, len(values), blockSize):
        selected = values[start:start + blockSize][kept[start:start + blockSize]]
        if len(selected) >= blockSize // 2:
            indices.append(start + (min(blockSize, len(values) - start) - 1) / 2)
            blockMedians.append(float(np.median(selected)))
    if len(blockMedians) < 2:
        raise ValueError("Need at least two blocks with 50% retained readings")

    centers = np.asarray(indices)
    medians = np.asarray(blockMedians)
    # Linear trend is a descriptive fit to block medians, not a clock drift rate.
    slope, intercept = np.polyfit(centers, medians, 1)
    fitChange = float(slope * (centers[-1] - centers[0]))
    report = {
        "unit": "Hz (audio beat note)",
        "samples_total": int(len(values)),
        "samples_retained": int(kept.sum()),
        "samples_rejected": int((~kept).sum()),
        "rejected_percent": float(100 * (~kept).mean()),
        "retained_median_hz": float(np.median(values[kept])),
        "retained_p05_hz": float(np.quantile(values[kept], 0.05)),
        "retained_p95_hz": float(np.quantile(values[kept], 0.95)),
        "block_size_samples": blockSize,
        "block_count": len(medians),
        "block_median_min_hz": float(medians.min()),
        "block_median_max_hz": float(medians.max()),
        "block_median_p05_hz": float(np.quantile(medians, 0.05)),
        "block_median_p95_hz": float(np.quantile(medians, 0.95)),
        "fitted_change_first_to_last_block_hz": fitChange,
        "first_10_block_median_hz": float(np.median(medians[:10])),
        "last_10_block_median_hz": float(np.median(medians[-10:])),
        "time_axis": "sample index; input CSV contains no timestamps or sampling interval",
    }
    return report, centers, medians


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--output-dir", type=Path, default=Path("outputs/wwv_frequency"))
    parser.add_argument("--window", type=int, default=101, help="Odd Hampel window in samples")
    parser.add_argument("--sigma", type=float, default=3.0, help="MAD-based rejection threshold")
    parser.add_argument("--block-size", type=int, default=1000, help="Samples per trend block")
    parser.add_argument("--duration-hours", type=float, help="Elapsed recording time, assuming uniform sampling")
    args = parser.parse_args()
    if args.block_size < 2:
        parser.error("block-size must be at least 2")
    if args.duration_hours is not None and args.duration_hours <= 0:
        parser.error("duration-hours must be positive")

    values = readFrequencies(args.input)
    kept = hampelMask(values, args.window, args.sigma)
    report, centers, medians = summarize(values, kept, args.block_size)
    report["hampel_window_samples"] = args.window
    report["hampel_sigma"] = args.sigma
    if args.duration_hours is not None:
        report["duration_hours"] = args.duration_hours
        report["estimated_sample_interval_seconds"] = args.duration_hours * 3600 / (len(values) - 1)
        report["fitted_drift_hz_per_hour"] = report["fitted_change_first_to_last_block_hz"] / (
            (centers[-1] - centers[0]) / (len(values) - 1) * args.duration_hours
        )
        report["time_axis"] = "estimated elapsed hours; assumes uniform sampling"

    scale = args.duration_hours / (len(values) - 1) if args.duration_hours is not None else 1
    args.output_dir.mkdir(parents=True, exist_ok=True)
    with (args.output_dir / "cleaned.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["sample_index", "frequency_hz"])
        writer.writerows((index, f"{value:.6f}") for index, value in enumerate(values) if kept[index])
    with (args.output_dir / "block_medians.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["center_sample_index", "estimated_elapsed_hours", "median_frequency_hz"])
        writer.writerows((f"{index:.1f}", f"{index * scale:.6f}" if args.duration_hours is not None else "", f"{median:.6f}")
                         for index, median in zip(centers, medians))
    (args.output_dir / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

    # Ensure plotting works when the user's home cache is read-only.
    os.environ.setdefault("MPLCONFIGDIR", tempfile.mkdtemp(prefix="wwv-mpl-"))
    os.environ.setdefault("XDG_CACHE_HOME", tempfile.mkdtemp(prefix="wwv-cache-"))
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    fig, axes = plt.subplots(2, 1, figsize=(10, 6), sharex=True, layout="constrained")
    axes[0].scatter(np.flatnonzero(kept)[::10] * scale, values[kept][::10], s=1, alpha=0.17, label="Retained (1 in 10 shown)")
    axes[0].plot(centers * scale, medians, color="tab:red", lw=1.5, label=f"{args.block_size}-sample median")
    axes[0].axhline(600, color="black", ls="--", lw=0.8, label="Nominal 600 Hz")
    axes[0].set_ylabel("Audio frequency (Hz)")
    axes[0].legend(loc="upper right", fontsize=8)
    axes[1].plot(centers * scale, medians, color="tab:red", lw=1.4)
    axes[1].axhline(600, color="black", ls="--", lw=0.8)
    axes[1].set_ylabel("Block median (Hz)")
    axes[1].set_xlabel("Estimated elapsed time (hours)" if args.duration_hours is not None else "Sample index (time interval unknown)")
    axes[1].grid(alpha=0.25)
    fig.savefig(args.output_dir / "trend.png", dpi=160)
    plt.close(fig)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
