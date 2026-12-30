// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::frames {
// Frame times from the game's own Present (the swap chain's vtable, chained). False while the renderer has no swap chain.
bool Install();
bool Installed() noexcept;
// Each finished frame: the tags given to it while it was built, OR'ed (0 for none), and its time, Present to Present, in ms.
using FrameResult = void (*)(std::uint32_t tag, double ms);
void SetCallback(FrameResult callback) noexcept;
void Tag(std::uint32_t tag) noexcept;
// The share of each frame the game spent inside Present, about two seconds' average (high while the graphics card or a
// frame cap sets the pace, near zero while the processor does); negative while unknown.
double WaitShare() noexcept;
// The game's presents so far (0 until the clock is installed): a frame number.
std::uint64_t Count() noexcept;
}  // namespace fss::frames
