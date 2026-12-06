# Sherman lock-backend experiments

These CloudLab pilots compare native-style Sherman, CAS, Mu, and Handoff. The [single hot-leaf results](hot-leaf-results.csv) use one key with no index lookup. The [multi-leaf pilot](multi-leaf-pilot.md) measures uniform and skewed updates across 37 leaves, including index lookup. The [figure gallery](figures/README.md) covers both. Neither pilot times structural mutations or exercises failover.

## What stays fixed

Every timed operation updates an existing record. The [fixture](hot-leaf.cc) assigns a single lock ID to each leaf and both writers verify the mapping before timing. [The leaf update](hot-leaf.inc) acquires ownership before reading the leaf and writes the same versioned record regardless of backend. External variants wait for the DSM write to complete before release. The native baseline uses Sherman's batched write/unlock, while `native-split` separates them.

The [C ABI bridge](lock-bridge.h) lets the Sherman fixture call the C++20 [`ClientEngine`](../../include/lock/bench/client.h) with one outstanding request per writer. A local `Released` event is not a retirement ACK. Keep polling through the collective Stop before closing the bridge. The adapter does not replicate page contents or recover ownership after failure.

## Build

Use a clean [Sherman checkout at `9bca4314`](https://github.com/thustorage/Sherman/tree/9bca43141f487f7a1b0492b88f106476eb3dbbf6) on Linux. Install or stage standard libibverbs, Boost coroutine/system, CityHash, libmemcached development headers, and memcached. Use a compiler and standard library with C++20 support (e.g. GCC 10 on Ubuntu 20.04). Set `LOCK` to this repository root and `SHERMAN` to the pinned Sherman checkout:

```sh
BENCH="$LOCK/experiments/sherman"
BUILD="$LOCK/build"
git -C "$SHERMAN" apply "$BENCH/standard-verbs.patch" "$BENCH/hot-leaf.patch"
CXX=g++-10 cmake -S "$LOCK" -B "$BUILD" -DLOCK_WITH_RDMA=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" --target lock_server lock_bench -j 5
g++-10 -std=c++20 -O2 -I"$LOCK/include" -c "$BENCH/lock-bridge.cc" -o "$BUILD/sherman-bridge.o"
ar rcs "$BUILD/libsherman_bridge.a" "$BUILD/sherman-bridge.o"
libs="$BUILD/libsherman_bridge.a;$BUILD/liblock_bench.a;$BUILD/liblock_rdma.a;$BUILD/liblock_core.a;ibverbs"
CXX=g++-10 cmake -S "$SHERMAN" -B "$SHERMAN/build" \
  -DSHERMAN_STANDARD_VERBS=ON -DSHERMAN_HOT_LEAF_DIR="$BENCH" \
  -DSHERMAN_BRIDGE_DIR="$BENCH" -DSHERMAN_BRIDGE_LIBS="$libs"
cmake --build "$SHERMAN/build" --target sherman-hot-leaf -j 5
```

`standard-verbs.patch` adapts the pinned code to CloudLab's ordinary verbs, regular pages, LID routing, and native lock words in host memory. `hot-leaf.patch` wires in the fixture and limits Sherman to one application worker per host. This is not a reproduction of stock Sherman's device-memory or local handover performance.

## Run on the staged CloudLab hosts

The [Python runner](run_sherman.py) sequences trials and writes `summary.csv`. It calls the [per-trial launcher](run-cloudlab-hot-leaf.sh) for Sherman-specific setup: Memcached enrollment, fixed writer placement, and lock process startup. The generic runner in `experiments/run.py` runs the lock microbenchmarks, not Sherman.

The launcher expects a CloudLab metadata directory containing `remote-dir` (a file containing the remote staging path) and `aptNNN.keys` for SSH host verification. It defaults to SSH user `tuglu` (override with `CLOUDLAB_USER`). Stage these paths under that remote directory:

| Host | Files |
| --- | --- |
| `apt176`, `apt177` | `sherman/dist/sherman-hot-leaf`; staged runtime libraries in `sherman/dist/lib/` if needed |
| `apt141` | `sherman/deps/usr/bin/memcached`, `lock/build/lock_server` |
| `apt147`, `apt149` | `lock_server` |

From the `lock/` root, use fresh ports and an unused output directory:

```sh
python3 experiments/sherman/run_sherman.py --first-port 28725 --output results/sherman \
  --cloudlab-run /path/to/metadata --backend mu --backend handoff \
  --workload uniform --workload zipf --repeats 3
```

`--dry-run` prints the sequential plan without SSH or writing files. Repeating a run uses the same key streams and rotates backend ordering between repetitions. The runner preserves per-writer logs and samples for independent validation.
