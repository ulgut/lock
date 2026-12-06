# Sherman pilot figures

The figures use the [`scientific-figure-making` skill](https://github.com/ChenLiu-1996/figures4papers/tree/daa2833f03878454cb9b6ad3f9ecb68acad36ade/scientific-figure-making). Unlike [Mason’s Twitter-KV benchmark](https://github.com/masondkl/lock/tree/4bb94487b499ff3d523073798fadb383b39c88f0/docs/benchmarks/twitter-kv), the Sherman pilots kept concurrency fixed at two writers. The curves below connect measured latency percentiles, not load settings. The [earlier throughput-versus-p99 scatter](throughput-vs-p99.png) is retained for reference.

## Performance by workload

![Throughput and p99 by workload and backend](performance-by-workload.png)

Bars and labels show the median of **three trials**. Whiskers show the observed min–max. When runs are nearly identical the whiskers may be small, but the median stays readable.

## Update latency percentiles

![Sherman update latency percentile curves](update-latency-percentiles.png)

Lines connect seven measured percentiles from p50 to p99.9; each plotted value is the median of three per-trial percentiles. Multi-leaf latency includes lookup; the single-hot-leaf fixture skips it.

## Mu versus Handoff by phase

![Phase latency comparison for Mu and Handoff](mu-handoff-phases.png)

Release ends at local client completion. These independent phase medians should not be summed or interpreted as release-to-successor latency.

## Reproduce

Inputs: [15 hot-leaf runs](../hot-leaf-results.csv), [30 multi-leaf runs](../multi-leaf-results.csv), and the [derived latency percentile table](../latency-percentiles.csv). From the `lock/` repository root:

```sh
uv run --python 3.12 --with 'matplotlib==3.10.7' python experiments/sherman/plot-sherman.py
```

The script writes 300-dpi PNG files here; use `--output` to render elsewhere. No connection to CloudLab is needed. To rebuild the percentile table from the original per-writer samples, pass the 45 run directories (ports 28721–28735 and 28750–28779) to `python3 experiments/sherman/summarize-hot-leaf.py --tail`.
