#pragma once

#include <cstdint>

// Lookup is timed separately because the single-leaf workload skips it.
struct LeafUpdateTiming {
    std::uint64_t acquire_ns;
    std::uint64_t read_ns;
    std::uint64_t mutate_write_ns;
    // Includes the data write when native Sherman batches it with unlock.
    std::uint64_t release_or_batched_write_ns;
    std::uint64_t total_ns;
};
