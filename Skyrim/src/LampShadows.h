// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::lamps {
using RenderFn = void (*)(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags);

// Lamp shadow reuse, after Faster Shadows for Fallout 4 ([LampShadows]). Hooks RenderMap's draw call and the batch
// renderer's per-pass draw; lamps' maps come through the sun module's RenderMap detour. False when off or a site is not
// the expected game code.
bool Install();
// [LampShadows] MaxResolution: the lamps' shadow maps are created no larger than this (the sun's keep the game's size).
// Installed at kPostLoad, before the renderer creates its targets, and only with the sun module's shadow map render hook
// (renderHooked), which keeps omni lamps' map areas in step. False when off, on VR, or the site is not the game's.
bool InstallMapSize(bool renderHooked);
// The lamps' shadow map size as created, and the size the game asked for (0 before the renderer created them).
std::uint32_t MapSize() noexcept;
std::uint32_t GameMapSize() noexcept;
// From the sun module's shadow map render, before a light that is not the sun draws: an omni lamp's hemisphere area, set
// in the game's map size, is moved to the created size (once per descriptor).
void FitMapArea(std::uint8_t* descriptor) noexcept;
// From the sun module's shadow map render, before one of the sun's focus maps draws (they share the lamps' slices): its
// area, set in the game's map size on every focus update, is moved to the created size.
void FitSunFocusMap(std::uint8_t* descriptor) noexcept;
// From the sun module's RenderMap detour, for lights that are not the sun. True when the call was handled here.
// A map another light (or the sun's focus shadows) drew into the lamps' slices.
void Written(std::uint8_t* descriptor);
bool Render(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags, RenderFn original);
// A sun cascade's main map that the staggered cascades redraw: static casters from a copy while the view stands still
// ([SunShadows] StaticShadowCache). True when the call was handled (drawn) here.
bool RenderSun(void* light, std::uint8_t* descriptor, int cascade, std::uint32_t* count, std::uint32_t flags, RenderFn original);
void Reset();
// The menu's switch for lamp reuse alone (installed only when [LampShadows] Reuse is not 0 at startup).
bool Installed() noexcept;
bool Live() noexcept;
void SetLive(bool on) noexcept;
// [Lab] ToggleSunCache: the development toggle switches only the sun cascades' static copies (to measure them alone).
void ToggleSunCache();
// [Lab] LampSkipCull / TogglePart=lampcull: timing experiment, cached lamps skip the game's caster gather.
bool SkipCullInstalled() noexcept;
bool SkipCull() noexcept;
void SetSkipCull(bool on) noexcept;
// Diagnostics: a sun cascade's main map is being drawn on this thread (cascade index), or no longer (-1).
void SetSunCascadeDraw(int cascade);
// Logs and clears that count (from the sun module's report, on the render thread).
void ReportCensus(double seconds);
// Unified pass-draw filter called from the sun module's batch-renderer pass-draw hook; returns true to skip the pass.
bool FilterPass(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest);
bool SetViaSite(bool on) noexcept;
}  // namespace fss::lamps
