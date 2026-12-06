#!/usr/bin/env python3
"""Render Sherman pilot figures from the checked-in per-trial CSV files."""
import argparse
import csv
from pathlib import Path
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.ticker import MaxNLocator, ScalarFormatter

ROOT = Path(__file__).resolve().parent
PROFILES = {"hot": "Single hot leaf", "uniform": "37 leaves · uniform", "zipf": "37 leaves · Zipf (0.99)"}
BACKENDS = {
    "native": ("Sherman native", "#272727", "#CFCECE", "xx", (0, (6, 2, 1, 2))),
    "native-split": ("Sherman native-split", "#767676", "#FFFFFF", "..", ":"),
    "cas": ("External CAS", "#42949E", "#42949E", "\\\\", (0, (2, 2))),
    "mu": ("Mu", "#B64342", "#F6CFCB", "//", "--"),
    "handoff": ("Handoff", "#0F4D92", "#0F4D92", None, "-"),
}
INK, SUB, GRID = "#272727", "#4D4D4D", "#E7E7E7"
# x = inverse tail probability; a log axis expands the high percentiles.
PERCENTILES = {"p50_us": 2, "p75_us": 4, "p90_us": 10, "p95_us": 20,
               "p99_us": 100, "p99_5_us": 200, "p99_9_us": 1000}
THROUGHPUT = "updates_per_s_approx"
P99 = "p99_us"

# Compact publication preset from scientific-figure-making (figures4papers).
plt.rcParams.update({
    "font.family": "sans-serif", "font.sans-serif": ["Arial", "Helvetica", "DejaVu Sans"],
    "font.size": 15, "text.color": INK, "axes.titlecolor": INK, "axes.labelcolor": INK,
    "axes.edgecolor": INK, "axes.linewidth": 2, "axes.spines.top": False,
    "axes.spines.right": False, "xtick.major.width": 1.4, "ytick.major.width": 1.4,
    "xtick.labelsize": 12, "ytick.labelsize": 12, "legend.frameon": False,
    "savefig.facecolor": "white",
})


def load():
    groups = {(p, b): [] for p in PROFILES for b in BACKENDS}
    seen = set()
    for filename in ("hot-leaf-results.csv", "multi-leaf-results.csv"):
        with (ROOT / filename).open() as file:
            for row in csv.DictReader(file):
                profile = row.get("workload", "hot")
                if row["run"] in seen:
                    raise ValueError(f"duplicate trial: {row['run']}")
                seen.add(row["run"])
                row[P99] = row["total_p99_us" if profile == "hot" else "update_with_lookup_p99_us"]
                groups[profile, row["backend"]].append(row)
    if any(len(rows) != 3 for rows in groups.values()):
        raise ValueError("expected three trials for every workload/backend pair")
    with (ROOT / "latency-percentiles.csv").open() as file:
        tails = list(csv.DictReader(file))
    by_run = {row["run"]: row for row in tails}
    if len(by_run) != len(tails) or by_run.keys() != seen:
        raise ValueError("latency percentile data must cover the same trials exactly once")
    for (profile, backend), rows in groups.items():
        for row in rows:
            tail = by_run[row["run"]]
            if (tail["workload"], tail["backend"]) != (profile, backend) or float(tail[P99]) != float(row[P99]):
                raise ValueError(f"latency data disagrees with trial summary: {row['run']}")
            quantiles = [float(tail[field]) for field in PERCENTILES]
            if not all(q > 0 for q in quantiles) or quantiles != sorted(quantiles):
                raise ValueError(f"invalid latency percentiles: {row['run']}")
            row.update(tail)
    return groups


def values(rows, field):
    scale = 1000 if field == THROUGHPUT else 1
    return [float(row[field]) / scale for row in rows]


def header(fig, title, subtitle, backends=BACKENDS, *, lines=False):
    fig.text(.055, .967, title, fontsize=24, weight="bold", va="top")
    fig.text(.055, .889, subtitle, fontsize=12, color=SUB, va="top")
    handles = []
    for b in backends:
        label, color, fill, hatch, linestyle = BACKENDS[b]
        if lines:
            handle = Line2D([], [], color=color, label=label, ls=linestyle, lw=2.2)
        else:
            handle = Patch(facecolor=fill, edgecolor="black", linewidth=1.15, hatch=hatch, label=label)
        handles.append(handle)
    legend = fig.add_axes((.05, .752, .90, .075))
    legend.set_axis_off()
    legend.legend(handles=handles, loc="center left", ncol=len(handles), fontsize=12)


def style(ax, axis="y"):
    ax.set_axisbelow(True)
    ax.grid(axis=axis, color=GRID, lw=.7)


def panel(ax, index, label):
    ax.set_title(f"{chr(97 + index)})  {label}", loc="left", weight="bold", fontsize=16, pad=12)


def finalize_figure(fig, output, name, note):
    fig.text(.055, .037, note, color=SUB, fontsize=11, va="bottom")
    fig.savefig(output / f"{name}.png", dpi=300)
    plt.close(fig)


def latency_percentiles(groups, output):
    fig, axes = plt.subplots(1, 3, figsize=(14, 5.8), sharex=True, sharey=True)
    x = list(PERCENTILES.values())
    for i, (ax, (profile, label)) in enumerate(zip(axes, PROFILES.items())):
        style(ax)
        panel(ax, i, label)
        for backend, (_, color, _, _, linestyle) in BACKENDS.items():
            rows = groups[profile, backend]
            series = [values(rows, field) for field in PERCENTILES]
            ax.plot(x, [median(trials) for trials in series], color=color, ls=linestyle, lw=2.2)
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.set_xticks([2, 10, 100, 1000], ["50", "90", "99", "99.9"])
        ax.set_yticks([10, 20, 40, 80, 160, 320])
        ax.yaxis.set_major_formatter(ScalarFormatter())
        ax.minorticks_off()
    axes[0].set_ylabel("Update latency (µs, log scale)")
    fig.supxlabel("Latency percentile (tail expanded)", y=.115)
    fig.tight_layout(pad=1.2, rect=(.012, .075, .995, .75))
    header(fig, "Sherman update latency percentiles",
           "CloudLab · two writers · one outstanding update per writer · fixed concurrency",
           lines=True)
    finalize_figure(fig, output, "update-latency-percentiles",
                    "Each line connects seven measured percentiles, taking the median across three trials. Multi-leaf latency includes lookup.")


def by_workload(groups, output):
    fig, axes = plt.subplots(1, 2, figsize=(13.4, 5.7))
    for i, (ax, field, title, ylabel) in enumerate(zip(
        axes, (THROUGHPUT, P99), ("Throughput", "Tail latency"),
        ("Thousand updates/s", "Update p99 (µs)"),
    )):
        style(ax)
        panel(ax, i, title)
        ceiling = 0
        for group, profile in enumerate(PROFILES):
            for j, (backend, (_, _, fill, hatch, _)) in enumerate(BACKENDS.items()):
                trial = values(groups[profile, backend], field)
                center, low, high = median(trial), min(trial), max(trial)
                ceiling = max(ceiling, high)
                x = group + (j - 2) * .155
                ax.bar(x, center, width=.138, color=fill, edgecolor=INK, linewidth=1.15, hatch=hatch)
                ax.errorbar(x, center, yerr=[[center - low], [high - center]],
                            color=INK, fmt="none", lw=1.15, capsize=2.5)
                label = f"{center:.0f}" if field == THROUGHPUT else f"{center:.1f}"
                ax.annotate(label, (x, high), xytext=(0, 4), textcoords="offset points",
                            ha="center", va="bottom", fontsize=9)
        ax.set_xticks(range(len(PROFILES)), PROFILES.values())
        ax.set_xlim(-.48, len(PROFILES) - .52)
        ax.set_ylim(0, ceiling * 1.13)
        ax.set_ylabel(ylabel)
        ax.yaxis.set_major_locator(MaxNLocator(nbins=6))
    fig.tight_layout(pad=1.2, rect=(.012, .07, .995, .75))
    header(fig, "Sherman performance by workload",
           "Three rotated repeats per configuration · 200,000 updates per trial")
    finalize_figure(fig, output, "performance-by-workload",
                    "Bar heights and labels show trial medians. Whiskers show the observed min–max, not confidence intervals.")


def phases(groups, output):
    fields = {
        "Acquire": "acquire_p50_us", "Leaf read": "read_p50_us",
        "Mutate\n+ write": "mutate_write_p50_us", "Release": "release_or_batched_write_p50_us",
    }
    fig, axes = plt.subplots(1, 3, figsize=(14, 5.7), sharey=True)
    for j, (ax, (profile, label)) in enumerate(zip(axes, PROFILES.items())):
        style(ax)
        panel(ax, j, label)
        for i, field in enumerate(fields.values()):
            for backend, offset in (("mu", -.17), ("handoff", .17)):
                series = values(groups[profile, backend], field)
                center = median(series)
                _, _, fill, hatch, _ = BACKENDS[backend]
                ax.bar(i + offset, center, .30, color=fill, edgecolor="black", linewidth=1.5, hatch=hatch)
                ax.errorbar(i + offset, center, yerr=[[center - min(series)], [max(series) - center]],
                            color=INK, fmt="none", lw=1.2, capsize=3)
                if field.startswith("release_"):
                    ax.text(i + offset, max(series) + .20, f"{center:.2f}", ha="center", fontsize=10)
        ax.set_xticks(range(len(fields)), list(fields))
        ax.set_ylim(0, 10)
    axes[0].set_ylabel("Median phase latency (µs)")
    fig.tight_layout(pad=1.2, rect=(.012, .07, .995, .75))
    header(fig, "Where Mu and Handoff differ",
           "Same Sherman data path · independent phase medians, not stacked latencies",
           backends=("mu", "handoff"))
    finalize_figure(fig, output, "mu-handoff-phases",
                    "Release ends at local completion, not successor grant or retirement. Index lookup is outside these phases.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "figures")
    args = parser.parse_args()
    groups = load()
    args.output.mkdir(parents=True, exist_ok=True)
    latency_percentiles(groups, args.output)
    by_workload(groups, args.output)
    phases(groups, args.output)


if __name__ == "__main__":
    main()
