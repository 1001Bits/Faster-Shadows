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
// False while the development toggle has switched Faster Shadows off.
bool LiveEnabled() noexcept;
// Whether the cascade hooks went in (Enabled=1 and the game's code as expected).
bool Installed() noexcept;
// Once the game's settings are read (data loaded): on Skyrim VR, keeps no cascade while the game accumulates its shadow
// maps first (bAccumulateShadowMapsFirst:VR, on by default), where a kept cascade hung the shadow draw in testing.
void CheckGameSettings();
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
// [Lab] ToggleRain: the development toggle switches only the rain occlusion slicing (it starts on).
void ToggleRain();
// True on the render thread while a waiting cascade's render runs with nothing drawn (its pass draws are left out).
bool Draining() noexcept;
}  // namespace fss::sun
