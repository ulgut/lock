# Sherman multi-leaf update pilot

This follows the [single hot-leaf pilot](hot-leaf-results.csv). **Handoff retained its lead over Mu under both distributions: +35% with uniform updates and +33% with Zipfian updates.** It roughly matched external CAS in throughput, but native Sherman still led.

## Results

Median of three rotated-order runs per backend and distribution (100,000 updates per writer per run). Each p99 pools both writers and includes lookup. See [all 30 runs](multi-leaf-results.csv) and the raw logs and samples under `/tmp/lock-sherman.dr9zn4/` (ports 28750–28779).

| Backend | Uniform updates/s | Uniform p99 | Zipf updates/s | Zipf p99 |
| --- | ---: | ---: | ---: | ---: |
| Sherman native, batched | 215,112 | 13.43 µs | 213,925 | 13.30 µs |
| Sherman native, separate write and unlock | 182,553 | 15.03 µs | 181,177 | 16.71 µs |
| External CAS | 149,595 | 21.55 µs | 146,245 | 22.11 µs |
| Mu | 111,363 | 27.49 µs | 110,872 | 27.30 µs |
| Handoff | **149,845** | **22.34 µs** | **147,763** | **21.94 µs** |

- Handoff beat Mu in every round: **+33–35% uniform**, **+32–34% Zipfian**. Median local release completion was **0.44 / 0.41 µs** with Handoff vs. **5.27 / 5.27 µs** with Mu (uniform / Zipfian). Acquire p50 was slightly *higher* with Handoff; the improvement shows up in the release path, not a measured cross-host grant interval. Root lookup and protected-leaf reads were each about 2.3–2.4 µs for both backends.
- Mu and Handoff switched writers on roughly half of the leaf updates: **482 vs. 479 per 1,000** uniform, **505 vs. 511** Zipfian. That is similar across the two backends but is not a queue-depth or direct-handoff count.
- Both writers verified the exact values of all 1,024 keys after every run, covering **6 million increments**. These remain healthy-path results, not a failover or a full Sherman workload comparison.

## Workload and checks

- Preload 1,024 ascending integer keys through Sherman's normal `Tree::insert` (including native splits). **37 leaves is an outcome, not a tuning parameter:** Sherman splits at 54 records into two halves of 27; ascending inserts leave 36 pages at 27 records and the rightmost page at 52 (`36 × 27 + 52 = 1,024`). This small fixture has one internal root and fits entirely in `apt176`'s host DRAM. No structural mutations or deletions during measurement.
- Pick the first key in each leaf as its representative. Each writer replays the same fixed pseudorandom stream across backends: **uniform** leaf selection, or **Zipfian** leaf selection with exponent 0.99 and the first leaf ranked hottest. This is a controlled update-only workload, not a stock Sherman or YCSB replay. One representative per leaf makes last-writer changes directly observable without adding ownership metadata to each record.
- Every timed operation runs the Sherman index lookup (cache probe when enabled, otherwise `page_search` from the root). Stock Sherman enables its index cache at root level 3; this tree is level 1, so the lookup issues a DSM READ of the internal root. The parallel sample measures lookup separately from the protected update. Once the candidate leaf is identified, acquire the lock before reading the 1 KiB leaf and writing the versioned 18-byte record.
- Both writers derive and compare the same dense canonical leaf-to-lock layout before starting. The fixture rejects native stripe collisions and checks each timed lookup against that layout. For all backends, both writers verify every preloaded key against exact counts derived independently from both streams, not just a sum.
- Same CloudLab nodes and variants as the hot-leaf pilot. The two native controls keep Sherman's native local-ticket code, but with **one worker per host** there are no local ticket handovers. The current setup doesn't compare what happens when many workers on a host can reuse ownership.

Cross-host switches count updates where another host was the last writer **to that leaf**, whether or not the two updates overlapped. Under uniform access there may be many switches despite little queueing; this isn't a measurement of queued successors or direct-transfer frequency. The latency labeled “update with lookup” adds the lookup and protected update sample **for the same operation** before pooling percentiles, rather than adding percentiles. Throughput uses the longer writer interval and excludes startup and final checks.

## Reproduce

Follow the [build and staging instructions](README.md). The runner provisions 64 lock slots for the 37 actual leaves, one lock per leaf. Use a fresh port each time. From the repository root:

```sh
python3 experiments/sherman/run_sherman.py --cloudlab-run /path/to/metadata \
  --output results/sherman-zipf --first-port 28742 --backend handoff --workload zipf
```
