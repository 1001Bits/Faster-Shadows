// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::rain {
// While it rains or snows, the precipitation occlusion map (the top-down depth map that keeps rain off under roofs) draws
// only every MapFrames frames; between, its matrix follows the main camera. False when a site is not the expected game
// code or Community Shaders (whose Skylighting reuses the pass) is loaded.
bool Install();
bool Installed() noexcept;
void Reset();
// [Lab] ToggleRain: whether the slicing runs (it starts on).
bool Live() noexcept;
void SetLive(bool on) noexcept;
}  // namespace fss::rain
