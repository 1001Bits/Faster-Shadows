// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::lamps {
using RenderFn = void (*)(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags);

// Lamp shadow reuse, after Faster Shadows for Fallout 4 ([LampShadows]). Hooks RenderMap's draw call and the batch
// renderer's per-pass draw; lamps' maps come through the sun module's RenderMap detour. False when off or a site is not
// the expected game code.
bool Install();
// From the sun module's RenderMap detour, for lights that are not the sun. True when the call was handled here.
// A map another light (or the sun's focus shadows) drew into the lamps' slices.
void Written(std::uint8_t* descriptor);
bool Render(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags, RenderFn original);
// A sun cascade's main map that the staggered cascades redraw: static casters from a copy while the view stands still
// ([SunShadows] StaticShadowCache). True when the call was handled (drawn) here.
bool RenderSun(void* light, std::uint8_t* descriptor, int cascade, std::uint32_t* count, std::uint32_t flags, RenderFn original);
void Reset();
// [Lab] ToggleSunCache: the development toggle switches only the sun cascades' static copies (to measure them alone).
void ToggleSunCache();
// Diagnostics: a sun cascade's main map is being drawn on this thread (cascade index), or no longer (-1).
void SetSunCascadeDraw(int cascade);
// Logs and clears that count (from the sun module's report, on the render thread).
void ReportCensus(double seconds);
}  // namespace fss::lamps
