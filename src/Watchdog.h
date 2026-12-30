// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace fps::watchdog {
// What the sun cull worker is doing, for the report (ShadowHooks.cpp sunworker::hang).
struct WorkerState {
    std::uint32_t thread{};    // 0: no worker
    std::uint32_t frameThread{};  // the thread that sets up the frames (the worker's kick), 0: unknown
    const char* stage{""};     // what it is busy with
    std::uint64_t busyMs{};    // how long it has been busy with that (0: idle)
};
using WorkerProbe = WorkerState (*)() noexcept;
// Two players' games stopped right after the sun cull worker engaged, with no wait on the worker logged (Nexus,
// 2026-10-29 and 2026-11-02, both 1.10.163). A freeze that nothing waits on (a thread spinning, or stuck in the engine)
// leaves no trace, so a watchdog thread asks the main thread for a small F4SE UI task about twice a second (loading
// screens and menus keep running them). When the game is in front and the main thread has not run one for `seconds`, or
// the worker has been busy with one stage that long, it logs where those threads are: the instruction and the return
// addresses on their stacks, as module+offset (the thread is suspended only to copy its registers and stack; nothing is
// allocated or logged meanwhile). Logs only; then again every 30 s while it lasts, and once more when it ends.
// Starts once (kGameDataReady); seconds 0: off.
void Start(std::uint32_t seconds, WorkerProbe worker);
void Stop() noexcept;
}
