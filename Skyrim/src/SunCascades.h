// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::sun {
// Hooks the per-cascade cull and the per-map render of the sun's shadow cascades. False when a site is not the expected
// game code; then nothing is hooked and the game draws every cascade itself.
bool Install();
// A load, a new game or a loading screen: kept maps and cameras no longer stand for the world.
void Reset(const char* why);
// The development toggle: switches the staggered cascades off or on at the next sun update, and logs the frame time of the
// window that ended.
void Toggle();
// Direct switch for the settings page (applies immediately without coalescing into Toggle).
void SetLiveEnabled(bool on);
// False while the development toggle has switched Faster Shadows off.
bool LiveEnabled() noexcept;
// Whether the cascade hooks went in (Enabled=1 and the game's code as expected).
bool Installed() noexcept;
// The menu's switches for single parts: the staggered cascades, and the hidden-caster culling (receiver masks; available
// only where it is installed and not left to another mod).
bool CascadesLive() noexcept;
void SetCascadesLive(bool on) noexcept;
bool MaskAvailable() noexcept;
bool MaskLive() noexcept;
void SetMaskLive(bool on);
// Once the game's settings are read (data loaded): on Skyrim VR, keeps no cascade while the game accumulates its shadow
// maps first (bAccumulateShadowMapsFirst:VR, on by default), where a kept cascade hung the shadow draw in testing.
void CheckGameSettings();
// Skyrim VR, [VR] AccumulateFirstOff (before CheckGameSettings): bAccumulateShadowMapsFirst:VR off from the next frame.
void SwitchOffAccumulateFirst();
// After every plugin's hooks are in (kDataLoaded): the registration hooks that wait for another mod's own there.
void InstallLate();
// [Lab] ToggleAggressive: the development toggle switches between the default and the aggressive staggering rules.
void ToggleAggressive();
// [Lab] ToggleNearAge: the development toggle switches only the nearest cascade's age cap (it starts on).
void ToggleNearAge();
// [Lab] ToggleInnerAge: the development toggle switches only the inner cascades' age cap (it starts on).
void ToggleInnerAge();
void ToggleMarks();
void ToggleMask();
// Once per frame before Present ([Lab] ReceiverMask): the main camera's depth for the receiver masks.
void CaptureReceiverDepth();
// [Lab] TogglePart=accfirst (Skyrim VR timing): asks for bAccumulateShadowMapsFirst:VR flipped at the next Present; `on`
// is the value it will take. False where the setting is not found.
bool RequestAccumulateFirst(bool& on);
// At Present, between frames: applies a requested flip.
void ApplyAccumulateFirst();
// [Lab] ToggleRain: the development toggle switches only the rain occlusion slicing (it starts on).
void ToggleRain();
// [Lab] GpuTimer: the GPU means since the last call, as a suffix for a window's log line (empty when the timer is off).
std::string GpuWindow();
// True on the render thread while a waiting cascade's render runs with nothing drawn (its pass draws are left out).
bool Draining() noexcept;
// Unified batch-renderer pass-draw call-site hooks: true when the sun module already hooked the two pass-draw call sites
// so LampShadows chains through them instead of stacking a second hook on the same call sites.
bool PassSitesHooked() noexcept;
void SetLampPassActive(bool active, bool hasEntryBackstop) noexcept;
}  // namespace fss::sun
