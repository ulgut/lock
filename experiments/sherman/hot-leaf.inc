// Included from Sherman's Tree.cpp to reuse its native inline lock helpers.
// These helpers update existing records in a tree that cannot split during a trial.
#include "hot-leaf-timing.h"
#include "lock-bridge.h"

#include <chrono>
#include <cstdlib>
#include <stdexcept>

namespace {
using BenchClock = std::chrono::steady_clock;
uint64_t nanos(BenchClock::time_point start, BenchClock::time_point end) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
}

int check_bridge(int result) {
    if (result < 0) {
        throw std::runtime_error(chimera_lock_error());
    }
    return result;
}

void await_bridge(chimera_lock *lock, int expected) {
    const auto deadline = BenchClock::now() + std::chrono::seconds(15);
    while (true) {
        const auto event = check_bridge(chimera_lock_poll(lock));
        if (event == expected) {
            return;
        }
        if (event != CHIMERA_LOCK_NO_EVENT) {
            throw std::runtime_error("unexpected lock event while updating leaf");
        }
        if (BenchClock::now() > deadline) {
            throw std::runtime_error("timed out waiting for leaf lock event");
        }
    }
}
} // namespace

GlobalAddress Tree::benchmark_root() { return get_root_ptr(nullptr, 0); }

GlobalAddress Tree::benchmark_find_leaf(Key key) {
    GlobalAddress address;
    if (enable_cache && index_cache->search_from_cache(key, &address, true)) {
        return address;
    }
    address = benchmark_root();
    for (unsigned hop = 0; hop < 64 && address != GlobalAddress::Null(); ++hop) {
        SearchResult result{};
        if (!page_search(address, key, result, nullptr, 0)) {
            break;
        }
        if (result.slibing != GlobalAddress::Null()) {
            address = result.slibing;
        } else if (result.is_leaf) {
            if (result.val != kValueNull) {
                return address;
            }
            break;
        } else if (result.level == 1) {
            return result.next_level; // Read this leaf only after acquiring the lock.
        } else {
            address = result.next_level;
        }
    }
    throw std::runtime_error("failed to locate preloaded key");
}

uint64_t Tree::benchmark_native_stripe(GlobalAddress address) {
    return CityHash64(reinterpret_cast<const char *>(&address), sizeof(address)) %
           define::kNumOfLock;
}

// The existing-record branch of leaf_page_store. The frozen tree cannot
// redirect a valid lookup, so encountering an unexpected range is fatal.
LeafUpdateTiming Tree::benchmark_increment(GlobalAddress address, Key key, chimera_lock *external,
                                           unsigned lock_id, bool native_split, Value &previous,
                                           uint64_t &switches) {
    auto &buffers = dsm->get_rbuf(0);
    auto *data = buffers.get_page_buffer();
    auto *cas = buffers.get_cas_buffer();
    GlobalAddress lock_addr{};
    lock_addr.nodeID = address.nodeID;
    lock_addr.offset = benchmark_native_stripe(address) * sizeof(uint64_t);
    const auto tag = dsm->getThreadTag();
    const auto start = BenchClock::now();
    if (external) {
        if (check_bridge(chimera_lock_acquire_id(external, lock_id)) != CHIMERA_LOCK_OK) {
            throw std::runtime_error("no external request slot");
        }
        await_bridge(external, CHIMERA_LOCK_ACQUIRED);
    } else {
        try_lock_addr(lock_addr, tag, cas, nullptr, 0);
    }
    const auto acquired = BenchClock::now();
    dsm->read_sync(data, address, kLeafPageSize);
    const auto read = BenchClock::now();
    auto *leaf = reinterpret_cast<LeafPage *>(data);
    if (leaf->hdr.level != 0 || key < leaf->hdr.lowest || key >= leaf->hdr.highest ||
        !leaf->check_consistent()) {
        // Fail closed. Do not release ownership after an invalid protected read.
        std::abort();
    }
    for (auto &record : leaf->records) {
        if (record.key != key || record.value == kValueNull) {
            continue;
        }
        if (record.value < previous || record.f_version != record.r_version) {
            std::abort();
        }

        // Only two writers increment this record. A value above our last write
        // means the other writer took a turn, not that either writer queued.
        if (record.value > previous) {
            ++switches;
        }
        ++record.value;
        previous = record.value;
        ++record.f_version;
        record.r_version = record.f_version;
        auto *update = reinterpret_cast<char *>(&record);
        auto target = GADD(address, update - data);
        // In the batched path there is no separate write completion timestamp.
        auto written = read;
        if (external || native_split) {
            // Wait for the DSM write completion before releasing ownership.
            dsm->write_sync(update, target, sizeof(LeafEntry));
            written = BenchClock::now();
            if (external) {
                check_bridge(chimera_lock_release(external));
                await_bridge(external, CHIMERA_LOCK_RELEASED);
            } else {
                unlock_addr(lock_addr, tag, cas, nullptr, 0, false);
            }
        } else {
            write_page_and_unlock(update, target, sizeof(LeafEntry), cas, lock_addr, tag, nullptr,
                                  0, false);
        }
        const auto end = BenchClock::now();
        return {nanos(start, acquired), nanos(acquired, read), nanos(read, written),
                nanos(written, end), nanos(start, end)};
    }
    std::abort();
}
