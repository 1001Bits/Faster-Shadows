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
    bool skipEmptyCascades{true};
    bool redrawMovingActors{true};  // redraw a kept cascade when a visible skinned actor inside it moves away from the sun
    bool sunStaticCache{false};  // experimental: a redrawn cascade's static casters from a copy while the view stands still
    // Skyrim VR: the staggered cascades on VR (verified against the code only).
    // Skyrim VR: switches the game's bAccumulateShadowMapsFirst:VR off. Not shipped and off: with it off Skyrim VR's own sun
    // shadows of things outside the view flicker (lab 2026-12-02, without Faster Shadows' hooks).
    bool vrAccumulateFirstOff{false};
    bool vrCascades{true};  // VR: kept cascades through the drain (+2-3% walking at headset resolution, 2026-11-28)
    // While it rains, the precipitation occlusion map draws every this many frames (1: every frame, as the game).
    std::uint32_t rainMapFrames{3};
    // Lamp shadow reuse.
    bool lampReuse{true};
    bool lampAlways{false};  // Reuse=3: copies even while the graphics card sets the pace (Reuse=1 rests then)
    bool lampAuto{false};  // Reuse=2: while the GPU limits the frame rate, a lamp keeps its copy only where that costs the GPU less
    std::uint32_t lampStillFrames{16};
    bool lampRefreshByTime{true};
    bool lampSkipOffscreen{false};  // off: misjudged lamps lost their shadows beside Community Shaders and ENB (two reports)
    std::uint32_t lampMaxResolution{2048};  // the lamps' shadow maps at most this size (0: the game's size)
    // [Lab], absent from the shipped INI: drives a test launch that has no console or input (Skyrim VR without a headset).
    std::string labConsole;           // commands run once at the main menu, separated by ';'
    std::string labWorldConsole;      // commands run once in the world, when the timer starts
    std::string labTogglePart;        // the toggle switches one part as the settings page does: cascades, mask, lamps, rain
    std::uint32_t labToggleSeconds{};  // switch on and off every this many seconds once in the world
    std::uint32_t labQuitSeconds{};    // quit this many seconds after the world loaded
    std::uint32_t labWalkSeconds{};    // walk forward, then back, this many seconds each (Skyrim VR, where the lab probe cannot)
    bool labToggleSunCache{};          // the toggle switches the sun cascades' static copies alone
    bool lampKeepSlices{false};        // a still lamp may keep last frame's statics-only slice uncleared instead of copying
    bool labLampScramble{};            // the engine's slice pick is moved every frame, so taking the old slice back always runs
    bool labLampForceHidden{};         // every still lamp with a copy counts as off screen (its copy alone is shown)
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
    bool labShots{};   // a screenshot (the game's own key) at the end of every toggle window
    bool labLampSkipCull{};  // timing experiment only: cached lamps skip the game's caster gather (breaks their lighting)
    float labSwayDegrees{}, labSwaySeconds{3.0f}, labHeadHeight{};  // the headset pose turns back and forth, raised by HeadHeight metres
    bool labInteriorCadence{};  // interiors keep sun cascades as exteriors do (off: every cascade draws every frame indoors)
    bool labVrSkip{};  // VR with early accumulation: kept cascades skip their cull, their list emptied, receivers marked from it
    bool labVrCopyGuard{true}, labVrEyeView{true};  // VR: kept cascades refuse the eye-buffer copy; the view follows the headset
    bool labGpuTimer{};  // GPU time of the shadow maps per frame in the toggle windows' log lines
    bool labFocusFit{true};  // with the lamps' maps capped, the sun's focus maps' areas follow (0: left at the game's size, to see why)
    bool labOpenShadersLate{true};  // beside Open Shaders on AE the pass-draw hooks go in after its own (0: before)
    bool labGpuAir{true};  // the receiver masks' volumetric air marked on the GPU (~0.005 ms) rather than the CPU (~0.6 ms in towns)
};

const Settings& GetSettings() noexcept;
void LoadSettings();
// Writes one key of FasterShadows.ini (the settings page).
void SaveSetting(const wchar_t* section, const wchar_t* key, const wchar_t* value);
}  // namespace fss
