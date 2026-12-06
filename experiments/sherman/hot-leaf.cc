#include "DSM.h"
#include "Tree.h"
#include "hot-leaf-timing.h"
#include "lock-bridge.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using LockHandle = std::unique_ptr<chimera_lock, decltype(&chimera_lock_close)>;

constexpr unsigned kFirstWriter = 4;
constexpr unsigned kSecondWriter = 5;
constexpr unsigned kLayoutKeyBase = 100;
constexpr Value kInitialValue = 1;
constexpr uint64_t kLayoutHashSeed = 14695981039346656037ull;
constexpr uint64_t kLayoutHashPrime = 1099511628211ull;

struct Options {
    std::string backend;
    unsigned writer_id;
    const char *peers;
    unsigned port;
    uint64_t updates;
    std::string workload;

    bool hot() const { return workload == "hot"; }
    bool zipf() const { return workload == "zipf"; }
    bool native() const { return backend == "native" || native_split(); }
    bool native_split() const { return backend == "native-split"; }
    unsigned peer_writer_id() const { return kFirstWriter + kSecondWriter - writer_id; }
    Key first_key() const { return hot() ? 42 : 1; }
    Key last_key() const { return hot() ? 42 : 1024; }
};

Options parse_options(int argc, char **argv) {
    Options options{argv[1],
                    static_cast<unsigned>(std::stoul(argv[2])),
                    argv[3],
                    static_cast<unsigned>(std::stoul(argv[4])),
                    std::stoull(argv[5]),
                    argc == 7 ? argv[6] : "hot"};
    const bool known_writer =
        options.writer_id == kFirstWriter || options.writer_id == kSecondWriter;
    const bool known_workload = options.hot() || options.zipf() || options.workload == "uniform";
    const bool known_backend = options.native() || options.backend == "cas" ||
                               options.backend == "mu" || options.backend == "handoff";
    if (!known_writer || !known_workload || !known_backend || options.updates == 0 ||
        options.updates > 10000000) {
        throw std::invalid_argument("invalid two-writer trial configuration");
    }
    return options;
}

// The two seeded streams are the same across backends. Replaying both streams
// outside the timed loop gives the expected value of every key.
std::vector<unsigned> key_stream(size_t updates, size_t leaves, bool zipf, unsigned writer) {
    std::mt19937 rng(0x83e7 + writer);
    std::vector<double> cumulative;
    double total = 0;
    for (size_t i = 0; i < leaves; ++i) {
        total += zipf ? std::pow(i + 1, -0.99) : 1.0;
        cumulative.push_back(total);
    }

    // Map the generator's full 32-bit range onto the cumulative weights.
    constexpr double kRandomRange = 4294967296.0;
    std::vector<unsigned> stream;
    stream.reserve(updates);
    while (stream.size() < updates) {
        const double roll = (rng() / kRandomRange) * total;
        const auto selected = std::upper_bound(cumulative.begin(), cumulative.end(), roll);
        stream.push_back(static_cast<unsigned>(selected - cumulative.begin()));
    }
    return stream;
}

struct LeafLayout {
    GlobalAddress root;
    std::map<uint64_t, unsigned> id_by_address;
    std::vector<Key> representative_keys;
    uint64_t fingerprint = kLayoutHashSeed;
};

LeafLayout preload_and_map_leaves(DSM &dsm, Tree &tree, const Options &options) {
    dsm.barrier("hot-ready");
    if (dsm.getMyNodeID() == 0) {
        for (Key key = options.first_key(); key <= options.last_key(); ++key) {
            tree.insert(key, kInitialValue);
        }
    }
    dsm.barrier("hot-initialized");

    LeafLayout layout;
    layout.root = tree.benchmark_root();
    if (dsm.getMyNodeID() != options.writer_id - kFirstWriter || layout.root.nodeID != 0 ||
        layout.root == GlobalAddress::Null()) {
        throw std::runtime_error("wrong root or writer placement");
    }

    // No splits after preload. Assign dense lock IDs by increasing first key,
    // so each writer independently derives the same leaf-to-lock mapping.
    std::set<std::pair<unsigned, uint64_t>> native_stripes;
    for (Key key = options.first_key(); key <= options.last_key(); ++key) {
        Value value = 0;
        if (!tree.search(key, value) || value != kInitialValue) {
            throw std::runtime_error("failed to find initial state");
        }
        const auto address = options.hot() ? layout.root : tree.benchmark_find_leaf(key);
        const auto id = layout.representative_keys.size();
        if (!layout.id_by_address.emplace(address.val, id).second) {
            continue;
        }

        layout.representative_keys.push_back(key);
        layout.fingerprint = (layout.fingerprint ^ address.val) * kLayoutHashPrime;
        layout.fingerprint = (layout.fingerprint ^ key) * kLayoutHashPrime;
        const auto node = static_cast<unsigned>(address.nodeID);
        const auto stripe = Tree::benchmark_native_stripe(address);
        if (!native_stripes.emplace(node, stripe).second) {
            throw std::runtime_error("native stripe collision in preloaded tree");
        }
    }
    if (!options.hot() && layout.representative_keys.size() < 16) {
        throw std::runtime_error("too few leaves in multi-leaf tree");
    }

    dsm.Put(kLayoutKeyBase + options.writer_id, &layout.fingerprint, sizeof(layout.fingerprint));
    dsm.barrier("leaf-layout");
    uint64_t peer_layout = 0;
    if (dsm.Get(kLayoutKeyBase + options.peer_writer_id(), &peer_layout) != sizeof(peer_layout) ||
        peer_layout != layout.fingerprint) {
        throw std::runtime_error("writers disagree on leaf-to-lock mapping");
    }
    return layout;
}

LockHandle open_lock_backend(const Options &options, unsigned leaf_count) {
    LockHandle handle(nullptr, chimera_lock_close);
    if (!options.native()) {
        const unsigned replicas[] = {1, 2, 3};
        handle.reset(chimera_lock_open_many(options.backend.c_str(), options.writer_id,
                                            options.peers, options.port, "mlx4_0", 1, replicas, 3,
                                            leaf_count));
        if (!handle) {
            throw std::runtime_error(chimera_lock_error());
        }
    }
    return handle;
}

void stop_lock_backend(chimera_lock *handle) {
    if (!handle) {
        return;
    }
    if (chimera_lock_stop(handle) != CHIMERA_LOCK_OK) {
        throw std::runtime_error(chimera_lock_error());
    }

    // Local release does not imply protocol retirement. Keep polling until
    // the collective Stop completes, before closing the transport.
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    while (Clock::now() <= deadline) {
        const auto event = chimera_lock_poll(handle);
        if (event == CHIMERA_LOCK_STOPPED) {
            return;
        }
        if (event != CHIMERA_LOCK_NO_EVENT) {
            throw std::runtime_error("unexpected lock event while stopping");
        }
    }
    throw std::runtime_error("external stop did not complete");
}

struct TrialSamples {
    std::vector<LeafUpdateTiming> updates;
    std::vector<uint64_t> lookups;
    uint64_t switches = 0;
    std::chrono::nanoseconds elapsed{};
};

TrialSamples measure_updates(DSM &dsm, Tree &tree, const Options &options, const LeafLayout &layout,
                             const std::vector<unsigned> &stream, chimera_lock *handle) {
    TrialSamples samples;
    samples.updates.reserve(stream.size());
    if (!options.hot()) {
        samples.lookups.reserve(stream.size());
    }
    std::vector<Value> previous(layout.representative_keys.size(), kInitialValue);

    dsm.barrier("hot-start");
    const auto start = Clock::now();
    for (const auto id : stream) {
        const Key key = layout.representative_keys[id];
        auto address = layout.root;
        uint64_t lookup_ns = 0;
        if (!options.hot()) {
            const auto begin = Clock::now();
            address = tree.benchmark_find_leaf(key);
            if (layout.id_by_address.at(address.val) != id) {
                throw std::runtime_error("leaf mapping changed during run");
            }
            lookup_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
        }
        const auto update = tree.benchmark_increment(
            address, key, handle, id, options.native_split(), previous[id], samples.switches);
        if (!options.hot()) {
            samples.lookups.push_back(lookup_ns);
        }
        samples.updates.push_back(update);
    }
    samples.elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
    return samples;
}

Value verify_final_values(Tree &tree, const Options &options, const std::vector<Value> &expected) {
    Value sum = 0;
    for (Key key = options.first_key(); key <= options.last_key(); ++key) {
        Value value = 0;
        if (!tree.search(key, value) || value != expected[key]) {
            throw std::runtime_error("wrong final value for key " + std::to_string(key) + ": got " +
                                     std::to_string(value) + ", expected " +
                                     std::to_string(expected[key]));
        }
        sum += value;
    }
    return sum;
}

void write_samples(const TrialSamples &samples) {
    std::ofstream updates("hot-leaf-latencies.csv");
    updates << "acquire_ns,read_ns,mutate_write_ns,release_or_batched_write_ns,total_ns\n";
    for (const auto &row : samples.updates) {
        updates << row.acquire_ns << ',' << row.read_ns << ',' << row.mutate_write_ns << ','
                << row.release_or_batched_write_ns << ',' << row.total_ns << '\n';
    }
    updates.close();
    if (!updates) {
        throw std::runtime_error("failed to write latency samples");
    }

    if (!samples.lookups.empty()) {
        std::ofstream lookups("leaf-lookup.csv");
        lookups << "lookup_ns\n";
        for (const auto ns : samples.lookups) {
            lookups << ns << '\n';
        }
        lookups.close();
        if (!lookups) {
            throw std::runtime_error("failed to write lookup samples");
        }
    }
}

void run_trial(const Options &options) {
    DSMConfig config;
    config.machineNR = 2;
    config.dsmSize = 1;
    DSM &dsm = *DSM::getInstance(config);
    dsm.registerThread();
    Tree tree(&dsm);
    const auto layout = preload_and_map_leaves(dsm, tree, options);
    const auto leaf_count = layout.representative_keys.size();
    const auto handle = open_lock_backend(options, leaf_count);

    const auto stream = key_stream(options.updates, leaf_count, options.zipf(), options.writer_id);
    std::vector<Value> expected(options.last_key() + 1, kInitialValue);
    for (const auto id : stream) {
        ++expected[layout.representative_keys[id]];
    }
    for (const auto id :
         key_stream(options.updates, leaf_count, options.zipf(), options.peer_writer_id())) {
        ++expected[layout.representative_keys[id]];
    }

    const auto samples = measure_updates(dsm, tree, options, layout, stream, handle.get());
    stop_lock_backend(handle.get());
    dsm.barrier("hot-finished");
    const auto final_sum = verify_final_values(tree, options, expected);
    write_samples(samples);

    std::cout << "SHERMAN_HOT_OK backend=" << options.backend << " dsm_node=" << dsm.getMyNodeID()
              << " lock_node=" << options.writer_id << " leaf=" << layout.root.val
              << " updates=" << options.updates << " elapsed_ns=" << samples.elapsed.count()
              << " final=" << final_sum << " switches=" << samples.switches
              << " workload=" << options.workload << " leaves=" << leaf_count
              << " keys=" << options.last_key() - options.first_key() + 1
              << " layout=" << layout.fingerprint << std::endl;
    dsm.barrier("hot-checked");
}
} // namespace

int main(int argc, char **argv) {
    if (argc != 6 && argc != 7) {
        std::cerr << "usage: sherman-hot-leaf BACKEND node peers port updates-per-node "
                     "[hot|uniform|zipf]\n";
        return 2;
    }
    try {
        run_trial(parse_options(argc, argv));
    } catch (const std::exception &e) {
        std::cerr << "SHERMAN_HOT_ERROR " << e.what() << std::endl;
        return 1;
    }
    return 0;
}
