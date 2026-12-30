// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace fss::gpu {
// Lab measurement ([Lab] GpuTimer): how long the graphics card spends drawing shadow maps each frame, and its time from one
// frame's end to the next, with timestamp queries read a few frames late without waiting. Render thread only.
void Enable(bool on) noexcept;
void MapBegin(bool lamp = false) noexcept;  // before a shadow map's render (lamp: a spot or omni lamp's map, else the sun's)
void MapEnd() noexcept;    // after it
void FrameEnd() noexcept;  // at Present, before the game's own Present

struct Totals {
    double shadowMs{};     // mean GPU ms per frame drawing shadow maps
    double lampMs{};       // the lamps' part of it
    double lampMaps{};     // lamp maps timed per frame
    double frameMs{};      // mean GPU ms from one frame's end to the next
    double busyMs{};       // mean GPU ms from a frame's first command to its Present (its work plus any idle inside it)
    std::uint32_t untimedMaps{};  // shadow maps drawn on another thread than the one presenting (not timed)
    std::uint32_t frames{};
};
// Means over the frames read since the last call.
Totals Take() noexcept;
}  // namespace fss::gpu
