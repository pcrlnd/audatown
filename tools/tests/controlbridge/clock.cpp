// SPDX-License-Identifier: GPL-3.0-only
// Feed the same queues as the audio engine. No wall-clock sleeps or device needed.
#include <windows.h>
#include "ac_clock.h"
#include <cassert>
#include <cstdio>

#ifdef NDEBUG
#error Run the clock regression test with assertions enabled.
#endif

using namespace au::control;

static void checkTimeline(double rate)
{
    constexpr uint64_t project = 42;
    constexpr int64_t twoHours = 7200'000'000'000LL;
    Clock reader(17);
    AcClock01 slot{};
    engine::project.store(project);
    reader.cursor(project, 7200., AC_STOPPED, rate);
    assert(reader.next(slot) == AC_OK && slot.project_ns == twoHours);
    assert((slot.flags & AC_F_VALID) && !(slot.flags & AC_F_OUTPUT));

    reader.cursor(project, 7200., AC_PLAYING, rate);
    assert(reader.next(slot) == AC_OK && slot.state == AC_PLAYING);
    const auto now = ticks();
    const auto ms = static_cast<int64_t>(frequency() / 1000);

    // A project rate need not match the output device. One device buffer
    // straddles the end of a loop, and the next starts midway through a grain.
    engine::prime(true);
    engine::grain(7200., 7200.01, 480, true, 7199., 7200.01);
    engine::grain(7199., 7199.01, 480, true, 7199., 7200.01);
    engine::output(now, 720, 48000., 20., false);
    engine::output(now + 15 * ms, 240, 48000., 20., false);
    assert(reader.next(slot) == AC_OK && slot.frames == 480);
    assert(slot.device_rate_hz == 48000. && slot.project_rate_hz == rate);
    assert(slot.project_ns == twoHours && slot.end_project_ns == twoHours + 10'000'000);
    assert(slot.flags == (AC_F_VALID | AC_F_OUTPUT | AC_F_LOOP | AC_F_BREAK));
    assert(slot.output_latency_ns == 20'000'000 && slot.project_id == project && slot.session_id == 17);
    const auto epoch = slot.epoch;
    const auto stream = slot.stream_id;
    const auto end = slot.end_qpc;
    assert(reader.next(slot) == AC_OK && slot.present_qpc == end && slot.frames == 240);
    assert(slot.epoch > epoch && (slot.flags & AC_F_BREAK) && slot.project_ns == twoHours - 1'000'000'000);
    const auto loopEpoch = slot.epoch;
    assert(reader.next(slot) == AC_OK && slot.frames == 240 && slot.epoch == loopEpoch);
    assert(slot.end_project_ns == twoHours - 990'000'000 && !(slot.flags & (AC_F_BREAK | AC_F_GAP)));
    assert(reader.next(slot) == AC_EMPTY);

    // A seek discards an unplayed tail. Padding has no timeline position.
    engine::grain(7199.01, 7199.02, 480, false, 0., 0.);
    engine::prime(true);
    engine::padding(120);
    engine::grain(9.25, 9.26, 480, false, 0., 0.);
    engine::output(now + 20 * ms, 600, 48000., 20., false);
    assert(reader.next(slot) == AC_OK && slot.stream_id != stream && slot.epoch > loopEpoch);
    assert(slot.project_ns == 9'250'000'000 && slot.frames == 480);
    assert((slot.flags & AC_F_GAP) && (slot.flags & AC_F_BREAK) && !(slot.flags & AC_F_LOOP));
    assert(reader.next(slot) == AC_EMPTY);

    // No sample of the old session may be published after the project changes.
    engine::grain(9.26, 9.27, 480, false, 0., 0.);
    engine::output(now + 33 * ms, 480, 48000., 20., false);
    engine::project.store(project + 1);
    reader.cursor(project + 1, 0., AC_STOPPED, rate);
    assert(reader.next(slot) == AC_OK && slot.project_id == project + 1 && slot.project_ns == 0);
    assert(reader.next(slot) == AC_EMPTY);
    engine::prime(false);
}

int main()
{
    checkTimeline(44100.);
    checkTimeline(48000.);
    checkTimeline(96000.);
    std::puts("Clock: two-hour offset, partial blocks, loop, seek, padding and project change passed.");
}
