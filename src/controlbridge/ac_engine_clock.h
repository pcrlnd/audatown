// SPDX-License-Identifier: GPL-3.0-only
// AudioControl 0.1. Compiled into the editor and its static au3-audio-io library.
// All functions on the callback path are bounded, allocation-free and noexcept.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace au::control::engine {
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<uint32_t>::is_always_lock_free);

template <class T, uint32_t N> class Spsc {
    static_assert((N & (N - 1)) == 0);
    alignas(64) std::atomic<uint32_t> writePos{0};
    // Each index owns a complete cache line; no producer/consumer false sharing.
    std::byte paddingW[64 - sizeof(writePos)]{};
    alignas(64) std::atomic<uint32_t> readPos{0};
    std::byte paddingR[64 - sizeof(readPos)]{};
    alignas(64) T values[N]{};

  public:
    bool put(const T& item) noexcept {
        const auto w = writePos.load(std::memory_order_relaxed);
        if (w - readPos.load(std::memory_order_acquire) >= N)
            return false;
        values[w & (N - 1)] = item;
        writePos.store(w + 1, std::memory_order_release);
        return true;
    }
    bool take(T& result) noexcept {
        const auto r = readPos.load(std::memory_order_relaxed);
        if (r == writePos.load(std::memory_order_acquire))
            return false;
        result = values[r & (N - 1)];
        readPos.store(r + 1, std::memory_order_release);
        return true;
    }
};

struct Grain {
    uint64_t generation, first, count;
    double start, end, loopStart, loopEnd;
};
struct Output {
    uint64_t generation, project, first, count;
    int64_t qpc;
    double rate, latencyMs;
    uint32_t discontinuity;
};

inline Spsc<Grain, 4096> prepared;
inline Spsc<Output, 2048> presented;
inline std::atomic<uint64_t> project{0};
inline std::atomic<uint64_t> overflows{0};

// Stream start and completed seek run while the producer is suspended and
// before the audio callback can read any newly prepared samples. Never reset
// queue indices across threads. Distinguish stale records by generation.
inline uint64_t generation = 0, boundProject = 0;
inline uint64_t preparedFrames = 0, presentedFrames = 0;
inline bool reportBreak = false;
inline void prime(bool playback) noexcept {
    ++generation;
    boundProject = playback ? project.load(std::memory_order_acquire) : 0;
    preparedFrames = presentedFrames = 0;
    reportBreak = true;
}

inline bool active() noexcept {
    return boundProject && project.load(std::memory_order_acquire) == boundProject;
}

// SequenceBufferExchange thread. Reuse the result of AdvancedTrackTime.
// At loop end the first return value is the right endpoint and the second
// value is the starting position of the NEXT grain.
inline void grain(double start, double end, size_t count, bool looping, double t0, double t1) noexcept {
    if (!active() || !count)
        return;
    if (!prepared.put({generation, preparedFrames, count, start, end, looping ? t0 : 0., looping ? t1 : 0.})) {
        overflows.fetch_add(1, std::memory_order_relaxed);
    }
    preparedFrames += count;
}
inline void padding(size_t count) noexcept {
    if (active())
        preparedFrames += count; // no time coverage for trailing padding
}

// Output callback. No locks, Qt, allocation, IPC, waiting or DLL calls.
inline void output(int64_t qpc, size_t count, double rate, double latencyMs, bool discontinuity) noexcept {
    if (!active())
        return;
    if (!count) {
        reportBreak = true;
        return;
    }
    reportBreak = reportBreak || discontinuity;
    if (!presented.put(
            {generation, boundProject, presentedFrames, count, qpc, rate, latencyMs, reportBreak ? 1u : 0u})) {
        overflows.fetch_add(1, std::memory_order_relaxed);
        reportBreak = true;
    } else {
        reportBreak = false;
    }
    presentedFrames += count;
}
} // namespace au::control::engine
