// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ShadowPolicy.h"
#include "ShadowOptimizations.h"
#include "CascadeCadence.h"
#include "VrCadence.h"
namespace fps {
// What the Mod Configuration Menu switches while the game runs (MenuSettings.h), as at startup.
struct MenuSwitches {
    bool enabled{true}, cadence{true}, skipCull{true}, smoothPacing{false}, crunchyBiscuit{false}, worker{true}, casterQuery{true},
         lampReuse{false}, lampAuto{true}, vrRedraw{true}, devControls{false};
};
struct Settings {
    bool enabled{true};
    bool dryRun{false};
    bool diagnostics{false};
    bool pointInteriors{false};
    // SPS 1.0.52 thresholds. The sun rule filters at the shadow-map registration
    // table, which all Fallout cascade casters (previs, precombines) pass through.
    // The caster rules are off by default: on top of the cascade cadence they gained nothing measurable.
    Rule sun{false, 1500.0f, 150.0f, 0.035f, 1};
    Rule point{false, 1000.0f, 150.0f, 0.035f, 0};
    float sunMinElevation{10.0f};
    // [SunShadows] SmallCasterCull (option SmallCasters) and its hidden tunables.
    TexelRule sunTexels{};
    // [SunShadows] FullMapFit (option FullFit): the grown cascade's far plane slack, of its depth range.
    float fullFitFarSlack{0.25f};
    // Staggered middle/far cascade updates (CascadeCadence.h). On unless the INI turns it off.
    bool cascadeCadence{true};
    CadenceSettings cadence{};
    // CadenceMaxSunTurn=0 (the default): the sun compares exactly, except while the game's own sun slides last
    // slowSunSeconds or longer (a slowed sun, SunSlideClock), when kept cascades wait through turns up to slowSunTurn
    // degrees. -1: always exact. A positive limit applies all the time and replaces this.
    bool slowSunAuto{true};
    float slowSunSeconds{3.0f};
    float slowSunTurn{0.05f};
    // [SunShadows] SunSlideTolerance (2026-11-18, on by default; the lab's sunslide before): with CadenceMaxSunTurn=0 kept
    // cascades also wait through the game's own one-second sun slides up to 0.05 degrees (CascadeCadence.h SunSlideApplies).
    bool sunSlideTolerance{true};
    // A cascade that keeps its previous map also skips its caster cull (previs) or registration.
    bool cadenceSkipCull{true};
    // A kept cascade also gets back its rectangle in the map (godrays' viewport). Not in the shipped INI: 0 is only for
    // the lab's before/after comparison (RestoreCascadeRect=0 brings back the 1.0.3 godray flicker).
    bool restoreCascadeRect{true};
    // Smooth frame pacing (CascadeCadence.h SmoothPacing): the middle and far cascades take turns, so every frame
    // skips one; evener frame times for a little less gain.
    bool smoothPacing{false};
    // The CrunchyBiscuit007 setting (CascadeCadence.h CrunchyBiscuit007): for 2 splits, near and far take turns.
    bool crunchyBiscuit{false};
    // Frames a rendered cascade keeps its fitted camera while it still covers the view (0: refit every frame).
    std::uint32_t holdFitFrames{0};
    // Gather the sun's cascade casters on a worker thread while the main thread draws the G-buffer.
    bool sunCullWorker{true};
    // With the worker: it also runs the sun's previs caster query, beside the main view's registration.
    bool casterQueryOnWorker{true};
    // [SunShadows] IsolateWorkerPrevis (2026-11-18, the lab's previsisolate before): with the worker, its cull switches
    // precombined visibility off for its own thread only, not for every thread of the game (ShadowHooks.cpp previsiso).
    bool isolateWorkerPrevis{true};
    // Hidden [SunShadows] SerializeQueuedLighting (2026-11-23, Far Harbor): with the worker, a new object's queued lighting is attached
    // by one thread at a time (ShadowHooks.cpp queuedlight). 0 leaves the game's calls as they are.
    bool serializeQueuedLighting{true};
    // Hidden: the worker registers its casters itself (1.0.1 on). 0 registers them through the engine's multithreaded
    // accumulation as 1.0 did, with the engine's helper threads' new shadow passes built on the main thread too.
    bool workerDirectRegistration{true};
    // Hidden: after this many seconds of one wait on the worker, write one minidump next to the log (0: none).
    std::uint32_t hangDumpSeconds{30};
    // Hidden: after this many seconds without an answer from the main thread (or with the worker busy with one stage),
    // the watchdog logs where they are (Watchdog.h; 0: no watchdog).
    std::uint32_t watchdogSeconds{10};
    // Read the sun-glare occlusion query without flushing the command buffer mid-frame.
    bool sunGlareNoFlush{false};
    // Lamp shadow reuse (LampCache.h): a reused lamp still renders every lampRefreshFrames-th frame in view; its
    // copies may use up to lampCacheMegabytes of video memory (0, the default since 2026-11-18: automatic, LampCopyBudget).
    std::uint32_t lampRefreshFrames{4};
    std::uint32_t lampStillRefreshFrames{16};  // a reused lamp whose last full draw saw nothing moving (LampStillRefresh)
    std::uint32_t lampCacheMegabytes{0};
    // Automatic lamp shadow reuse engages where at least this many shadowed lamps are in view (LampCache.h LampAuto).
    std::uint32_t lampAutoLamps{2};
    // RefreshByTime (LampAge): above 60 FPS a reused lamp waits as long as its frame count lasts at 60 FPS.
    bool lampRefreshByTime{true};
    // LightFromCopy (1.0.8): a reused lamp's light pass samples its copy; the copy no longer goes back into the shared slices
    // (lampcache::slices, timed 2026-11-12 as the lab's lampslices).
    bool lampLightFromCopy{true};
    // SkipOffscreen (2026-11-14; hardened spot farPlane + unit-mesh guard): a shadowed lamp whose light lies outside
    // the view skips its shadow maps that frame. OcclusionCull: 0 = off, 1 = on (exteriors), 2 = auto (on in exterior
    // cells trusted by Precombines Baker / RuntimeBaker.dll; default).
    bool lampSkipOffscreen{true};
    std::uint32_t lampOcclusionCull{2};
    // [RainOcclusion] MapFrames (1.0.8): while it rains the rain occlusion map renders every this many frames, its matrix every
    // frame (rainslice; 1 renders every frame). SkipQuery skips DoQuery's rain block on kept frames and aligns with sun redraws.
    std::uint32_t rainMapFrames{3};
    bool rainSkipQuery{true};
    // [Optimizations] ExtraQueryJobs (1.0.8): engine jobs beside the 3 of each dynamic-object query, which take objects in
    // chunks (dynquery: 0 keeps the engine's jobs). CameraBatchCull enables bCullingBatch for MainAccum on previs frames.
    std::uint32_t queryJobs{4};
    bool cameraBatchCull{false};
    // Fallout 4 VR: stale cascades join the game's own staggered refits (VrCadence.h).
    VrCadenceSettings vr{};
    bool spotLights{true};
    bool actorShadows{false};
    float actorMinDistance{3500.0f};
    bool actorPointLights{true};
    bool rainOcclusion{false};
    float rainMinRadius{128.0f};
    std::uint32_t toggleKey{0x79}; // Windows VK_F10, not a DirectInput scan code.
    // Development controls: the compare key above works only with these on (off by default).
    bool devControls{false};
    MenuSwitches live{};
    MenuSwitches iniDefaults{};
    std::uint32_t reportSeconds{60};
    // Volume analysis and memoization start off pending live tests.
    std::uint32_t optimizations{SquaredDistance | LightSnapshot | BatchCounters};
};
Settings LoadSettings();
}
