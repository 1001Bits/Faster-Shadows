// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace fss::gpu {
// Lab measurement ([Lab] GpuTimer): how long the graphics card spends drawing shadow maps each frame, and its time from one
// frame's end to the next, with timestamp queries read a few frames late without waiting. Render thread only.
void Enable(bool on) noexcept;
void MapBegin() noexcept;  // before a shadow map's render
void MapEnd() noexcept;    // after it
void FrameEnd() noexcept;  // at Present, before the game's own Present

struct Totals {
    double shadowMs{};     // mean GPU ms per frame drawing shadow maps
    double frameMs{};      // mean GPU ms from one frame's end to the next
    std::uint32_t frames{};
};
// Means over the frames read since the last call.
Totals Take() noexcept;
}  // namespace fss::gpu
