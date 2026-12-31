// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "ac_abi_01.h"
#include "ac_engine_clock.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <limits>

namespace au::control {
inline int64_t ticks() noexcept {
    LARGE_INTEGER n{};
    QueryPerformanceCounter(&n);
    return n.QuadPart;
}
inline uint64_t frequency() noexcept {
    LARGE_INTEGER n{};
    QueryPerformanceFrequency(&n);
    return static_cast<uint64_t>(n.QuadPart);
}
inline bool validTime(double s) noexcept {
    return std::isfinite(s) && std::abs(s) < 9.22e9;
}
inline int64_t ns(double seconds) noexcept {
    return validTime(seconds) ? std::llround(seconds * 1e9) : 0;
}

// Only the DLL clock worker calls next(). The UI never shares a queue lock
// with audio. Published UI and output positions are intentionally distinct.
class Clock final {
    uint64_t session, freq;
    std::mutex guard;
    AcClock01 ui{}, sample{};
    // A small history for low-rate control queries. It is separate from the
    // external real-time reader and is never accessed on the audio thread.
    std::array<AcClock01, AC_CLOCK_SLOTS> recent{};
    size_t cursorIndex = 0, recentCount = 0;
    uint64_t sequence = 0, lastProject = 0, lastStream = 0, lastFrame = 0;
    int64_t lastTick = 0, lastNs = 0, sentCursor = 0;
    bool gap = false, haveG = false, haveO = false, hasOutput = false;
    engine::Grain g{};
    engine::Output o{};
    uint64_t offset = 0;
    int64_t baseQpc = 0;
    double phase = 0., scale = 1.;
    bool cut = true;
    int64_t frameTicks(uint64_t f) const noexcept { return std::llround(double(f) * freq / o.rate * scale); }
    void anchor() noexcept {
        const auto predicted = o.qpc + std::llround(o.latencyMs * freq / 1000.);
        const auto jitter = std::llabs(predicted - lastTick);
        // Keep adjacent blocks contiguous when the driver batches callbacks.
        // Re-anchor on a seek, long scheduling gap, underflow or resume.
        cut = !lastStream || lastStream != o.generation || o.discontinuity || lastFrame != o.first ||
              jitter > static_cast<int64_t>(freq / 20);
        if (cut) {
            baseQpc = predicted;
            phase = 0.;
            scale = 1.;
            if (lastStream == o.generation && lastTick && jitter > static_cast<int64_t>(freq / 20))
                gap = true;
        } else {
            baseQpc = lastTick;
            // A device's actual sample rate may drift from nominal. Track the
            // low-frequency phase error of the callback/latency estimate.
            // Slew by at most 0.1 percent, never interpolate across a break.
            const double seconds = double(o.count) / o.rate;
            const double error = double(predicted - lastTick) / freq;
            phase += std::min(1., seconds / .5) * (error - phase);
            scale = 1. + std::clamp(phase / 2., -.001, .001);
        }
    }

  public:
    explicit Clock(uint64_t id) : session(id), freq(frequency()) {
        ui.size = sizeof ui;
        ui.session_id = session;
        ui.qpc_frequency = freq;
        ui.state = AC_UNKNOWN;
    }
    std::atomic<uint64_t> epoch{1}, stream{0}, published{0}, outputCount{0}, lastOutputEpoch{0};
    void cursor(uint64_t project, double seconds, uint32_t state, double rate) {
        AcClock01 c{};
        c.size = sizeof c;
        c.session_id = session;
        c.project_id = project;
        c.project_rate_hz = rate;
        c.state = state;
        c.qpc_frequency = freq;
        c.present_qpc = c.end_qpc = ticks();
        c.flags = project && validTime(seconds) ? AC_F_VALID : 0u;
        c.project_ns = c.end_project_ns = ns(seconds);
        c.epoch = epoch.load();
        std::lock_guard lock(guard);
        ui = c;
    }
    bool atPresent(uint64_t project, AcClock01& out) {
        const auto now = ticks();
        std::lock_guard lock(guard);
        for (size_t age = 0; age < recentCount; ++age) {
            const auto& c = recent[(cursorIndex + recent.size() - 1 - age) % recent.size()];
            if (c.project_id != project || c.epoch != epoch.load() || c.present_qpc > now || c.end_qpc <= now)
                continue;
            out = c;
            const double fraction = double(now - c.present_qpc) / double(c.end_qpc - c.present_qpc);
            out.project_ns = std::llround(c.project_ns + fraction * (double(c.end_project_ns) - c.project_ns));
            return true;
        }
        return false;
    }
    AcCode next(AcClock01& dst) {
        AcClock01 old = sample;
        {
            std::lock_guard lock(guard);
            sample = ui;
        }
        const bool changed = lastProject != sample.project_id || old.state != sample.state;
        if (changed) {
            lastProject = sample.project_id;
            lastStream = 0;
            lastTick = 0;
            sentCursor = 0;
            stream.store(0);
            hasOutput = false;
        }
        if (sample.present_qpc != 0 &&
            (!sentCursor || sample.present_qpc - sentCursor >= static_cast<int64_t>(freq / 60) ||
             (sample.state != AC_PLAYING && sample.project_ns != old.project_ns))) {
            dst = sample;
            sentCursor = sample.present_qpc;
            if (changed)
                dst.flags |= AC_F_BREAK;
            dst.sequence = ++sequence;
            dst.epoch = epoch.load();
            dst.stream_id = stream.load();
            published.store(sequence);
            return AC_OK;
        }
        // Merge by absolute frame intervals. Counting lost and discarded
        // samples prevents ever shifting the timeline after queue saturation.
        for (int budget = 0; budget < 128; ++budget) {
            if (!haveO) {
                if (!engine::presented.take(o))
                    return AC_EMPTY;
                if (!o.project || o.project != sample.project_id || !o.count ||
                    !(o.rate >= 1000. && o.rate <= 1000000.) || !(o.latencyMs >= 0. && o.latencyMs <= 10000.) ||
                    o.qpc <= 0) {
                    gap = true;
                    continue;
                }
                haveO = true;
                offset = 0;
                anchor();
            }
            if (!haveG) {
                if (!engine::prepared.take(g)) {
                    // Prepared metadata is published before its samples.
                    // Padded terminal silence may have no corresponding grain.
                    gap = true;
                    haveO = false;
                    continue;
                }
                haveG = true;
            }
            const auto frame = o.first + offset;
            if (g.generation < o.generation || (g.generation == o.generation && g.first + g.count <= frame)) {
                haveG = false;
                continue;
            }
            if (g.generation > o.generation || g.first >= o.first + o.count) {
                haveO = false;
                gap = true;
                continue;
            }
            if (g.first > frame) {
                gap = true;
                offset = g.first - o.first;
                continue;
            }
            const auto count = std::min(g.first + g.count - frame, o.count - offset);
            const auto first = offset;
            offset += count;
            haveG = g.first + g.count != frame + count;
            haveO = offset < o.count;
            if (!count || count > UINT32_MAX || !validTime(g.start) || !validTime(g.end) ||
                sample.state != AC_PLAYING || sample.project_id != o.project) {
                gap = true;
                continue;
            }
            const auto at = [&](uint64_t f) {
                return ns(g.start + (g.end - g.start) * (double(f - g.first) / g.count));
            };
            AcClock01 c = sample;
            c.flags = AC_F_VALID | AC_F_OUTPUT;
            c.stream_id = o.generation;
            c.device_rate_hz = o.rate;
            c.frames = static_cast<uint32_t>(count);
            c.output_latency_ns = ns(o.latencyMs / 1000.);
            c.present_qpc = baseQpc + frameTicks(first);
            c.end_qpc = baseQpc + frameTicks(offset);
            c.project_ns = at(frame);
            c.end_project_ns = at(frame + count);
            if (g.loopEnd > g.loopStart && validTime(g.loopStart) && validTime(g.loopEnd)) {
                c.flags |= AC_F_LOOP;
                c.loop_start_ns = ns(g.loopStart);
                c.loop_end_ns = ns(g.loopEnd);
            }
            if (gap)
                c.flags |= AC_F_GAP;
            if ((cut && !first) || gap || !hasOutput || std::abs(double(c.project_ns) - lastNs) > 1000.) {
                c.flags |= AC_F_BREAK;
                if (hasOutput)
                    epoch.fetch_add(1);
            }
            gap = false;
            hasOutput = true;
            c.epoch = epoch.load();
            c.sequence = ++sequence;
            lastFrame = frame + count;
            lastTick = c.end_qpc;
            lastNs = c.end_project_ns;
            lastStream = o.generation;
            stream.store(lastStream);
            published.store(sequence);
            lastOutputEpoch.store(c.epoch);
            {
                std::lock_guard lock(guard);
                recent[cursorIndex] = c;
                cursorIndex = (cursorIndex + 1) % recent.size();
                if (recentCount < recent.size())
                    ++recentCount;
            }
            outputCount.fetch_add(1);
            dst = c;
            return AC_OK;
        }
        return AC_BUSY;
    }
};
} // namespace au::control
