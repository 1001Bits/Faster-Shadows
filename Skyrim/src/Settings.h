// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once
#include "CascadeCadence.h"

namespace fss {
struct Settings {
    bool enabled{true};
    bool diagnostics{false};
    bool developmentControls{false};
    std::uint32_t toggleKey{68};  // DirectInput scan code: F10
    std::uint32_t reportSeconds{60};

    bool cascadeCadence{true};
    CadenceSettings cadence{};
    CadenceSettings cadenceAggressive{};  // the Aggressive values on top of the rest ([Lab] ToggleAggressive)
    float maxSunTurnDegrees{0.0f};  // 0: automatic (0.05), -1: exact, > 0: that many degrees
    bool smoothPacing{false};
    bool crunchyBiscuit007{false};
    bool aggressive{false};  // opt-in: middle cascade every 4th frame, far every 8th, longer age caps
    bool skipEmptyCascades{true};
    bool sunStaticCache{false};  // experimental: a redrawn cascade's static casters from a copy while the view stands still
    // Skyrim VR: the staggered cascades on VR (verified against the code only).
    bool vrCascades{false};  // off on VR until its accumulation jobs are understood (a kept cascade hung the draw there)
    // While it rains, the precipitation occlusion map draws every this many frames (1: every frame, as the game).
    std::uint32_t rainMapFrames{3};
    // Lamp shadow reuse.
    bool lampReuse{true};
    bool lampAuto{true};  // Reuse=2: while the GPU limits the frame rate, a lamp keeps its copy only where that costs the GPU less
    std::uint32_t lampStillFrames{16};
    bool lampRefreshByTime{true};
    bool lampSkipOffscreen{true};
    // [Lab], absent from the shipped INI: drives a test launch that has no console or input (Skyrim VR without a headset).
    std::string labConsole;           // commands run once at the main menu, separated by ';'
    std::string labWorldConsole;      // commands run once in the world, when the timer starts
    std::uint32_t labToggleSeconds{};  // switch on and off every this many seconds once in the world
    std::uint32_t labQuitSeconds{};    // quit this many seconds after the world loaded
    bool labToggleSunCache{};          // the toggle switches the sun cascades' static copies alone
    bool labToggleAggressive{};        // the toggle switches between default and aggressive staggering
    bool labToggleNearAge{};           // the toggle switches only the nearest cascade's age cap (starts on; 17 ms if unset)
    bool labToggleRain{};              // the toggle switches only the rain occlusion slicing (starts on)
    bool labToggleInnerAge{};          // the toggle switches only the inner cascades' age cap (starts on; 25 ms if unset)
    bool labToggleMarks{};             // the toggle switches only the receiver marks (starts on; off: waiting cascades gather)
    bool labNoMarks{};                 // the receiver-mark hooks stay out
    std::uint32_t labReceiverMask{};   // [Lab] override: 1 count the casters the receiver masks would leave out; 2 leave them out
    std::uint32_t receiverMask{};      // in effect: 0 off, 1 counting only, 2 leaving casters out ([SunShadows] ReceiverMask)
    bool labToggleMask{};              // the toggle switches only the receiver masks' leaving out (starts on)
    int labProbeColumn{-1}, labProbeRow{-1};  // diagnostics: a depth tile whose receiver cells and left-out casters are logged
    bool labCellsDirect{};  // the receiver cell pass with one global atomic per pixel (the earlier form, ~4x the GPU time)
    bool labMaskNearest{true};  // the receiver masks also for the nearest cascade ([Lab] MaskNearest=0 leaves it out)
    bool labGpuTimer{};  // GPU time of the shadow maps per frame in the toggle windows' log lines
    bool labOpenShadersLate{true};  // beside Open Shaders on AE the pass-draw hooks go in after its own (0: before)
    bool labGpuAir{true};  // the receiver masks' volumetric air marked on the GPU (~0.005 ms) rather than the CPU (~0.6 ms in towns)
};

const Settings& GetSettings() noexcept;
void LoadSettings();
// Writes one key of FasterShadows.ini (the settings page).
void SaveSetting(const wchar_t* section, const wchar_t* key, const wchar_t* value);
}  // namespace fss
