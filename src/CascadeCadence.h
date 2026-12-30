// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ShadowOptimizations.h"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace fps {
// Staggered sun-cascade updates. BSShadowDirectionalLight::Render(mask) (OG 0x28CA710,
// AE 0x2250340) renders a cascade, and computes its world->shadow matrix
// (BSLight::ComputeProjection inside RenderShadowMap), only for set mask bits. A cascade
// left out keeps both its depth slice and the matrix that produced it, so lighting
// samples a consistent map that is a frame older. Cascade 0 renders every frame unless
// NearCascadeInterval says otherwise. A cascade renders anyway after a long gap, a move, a
// turn, a sun change, a cell change or a different shadow-map slot, projection or owner.
struct CadenceSettings {
    std::uint32_t midInterval{2}, farInterval{2};
    // The nearest cascade's interval (NearCascadeInterval). 1, the default: every frame. 2: every other frame, for
    // players with 2 splits (asked on Nexus 2026-10-28): with farInterval 2 and maxWaiting 1 the two cascades take
    // turns, so every frame draws one. Moving shadows close by then update at half rate.
    std::uint32_t nearInterval{1};
    std::uint32_t maxWaiting{1};  // cascades that may keep their map in the same frame
    // Age limits (CascadeAge): a kept middle or far cascade may wait up to this long instead of only its frame interval,
    // so at high frame rates it keeps its map for the same time a 60 fps player's does. 0: the frame intervals only.
    float midMaxAgeMs{0}, farMaxAgeMs{0};
    std::uint32_t maxAgeFrames{32};
    float maxMove{64.0f};        // game units since the cascade last rendered
    float minTurnCosine{0.99939f};  // cos(2 degrees) of the camera rotation since then
    float coveredMinTurnCosine{0.9659258f};  // cos(15 degrees) when FullMapFit's rendered box still covers the turned view
    // cos of the largest sun turn (blended direction) a kept cascade may wait through. 1: any change
    // of the sun target, previous direction or blend progress redraws, bit for bit as before.
    float minSunCosine{1.0f};
    // 0: these rules. 1: the staggered rules of Fallout 4 Community Shaders (StaggeredCadence.h),
    // which use only the two intervals; kept for timing the two against each other.
    std::uint32_t policy{0};
};
// Smooth frame pacing (SmoothPacing / the menu's switch): the far cascade keeps the middle cascade's interval and
// only one cascade waits per frame, so with intervals of 2 the middle and far cascades take turns and every frame
// skips one of them. The shipped 2/4 schedule leaves every fourth frame with neither, so frame times alternate more.
inline CadenceSettings SmoothPacing(CadenceSettings s) noexcept {
    if (s.midInterval >= 2) s.farInterval = s.midInterval;
    s.maxWaiting = 1;
    return s;
}
// The CrunchyBiscuit007 setting (the menu's switch, named after the player who asked for it on Nexus, 2026-10-28):
// smooth pacing with the nearest cascade every other frame too. With 2 splits the near and far cascades then take
// turns, so every frame draws exactly one of them. With 3 splits it stays smooth pacing (the nearer cascade wins ties).
inline CadenceSettings CrunchyBiscuit007(CadenceSettings s) noexcept {
    s = SmoothPacing(s);
    if (s.nearInterval < 2) s.nearInterval = 2;
    return s;
}
struct CascadeView {
    Vec3 eye{};
    std::array<float, 9> rotation{};  // camera world rotation, row-major
    std::array<float, 6> frustum{};  // viewer left/right/top/bottom/near/far
    bool orthographic{};
    std::uintptr_t light{};
    std::array<std::uintptr_t, 4> cameras{}, accumulators{};
    // Native +0x200 is the target, not the interpolated camera direction.
    // The camera also depends on +0x210 and +0x220 while the sun blends.
    Vec3 sun{}, sunPrevious{};
    float sunBlendProgress{1.0f};
    std::uintptr_t cell{};
    std::array<std::uint64_t, 4> slots{};  // depth target << 32 | slice, per cascade
    std::uint32_t count{};
    // The view depth at which each cascade ends (UpdateCamerasI, light +0x250; zero when unknown, as on VR).
    std::array<float, 4> splitEnds{};
    float frameMs{};  // the smoothed frame time for the age limits; 0 unknown (the frame intervals only)
};
// A cascade's interval under an age limit: its frame interval, or as many frames as fit in maxAgeMs at this frame time,
// whichever is longer, at most `cap`.
inline std::uint32_t AgedInterval(std::uint32_t frames, float maxAgeMs, float frameMs, std::uint32_t cap) noexcept {
    if (!(maxAgeMs > 0.0f) || !(frameMs > 0.0f) || frames <= 1) return frames;
    const float fit = maxAgeMs / frameMs;
    const auto aged = fit >= static_cast<float>(cap) ? cap : static_cast<std::uint32_t>(fit);
    return aged > frames ? aged : frames;
}
// Whether a cascade's end moved out since its map was drawn: a mod that raises the shadow distance at run time (Shadow
// Boost, Dynamic Performance Tuner) moves the last end outwards, and a kept map then leaves the new band at the shadow
// edge without shadows. A small margin keeps such mods' steady small changes from refusing every kept cascade; an end
// that moved in is harmless (the kept map covers more than the cascade now needs).
inline bool SplitEndGrew(float drawn, float now) noexcept {
    return std::isfinite(drawn) && std::isfinite(now) && drawn > 0.0f && now > drawn * 1.02f;
}
// How long the game's sun shadow slides take. UpdateCamerasI moves the shadow direction from its previous step to the new
// one over fSunShadowUpdateTime seconds: while the blend progress t is below 1 it adds frame time / fSunShadowUpdateTime
// every frame (Ghidra OG 2026-10-23; the field verify_port checks at light +0x220). Players who slow the sun's shadows down
// (a player on Nexus, 2026-10-30: fSunShadowUpdateTime=10, fSunUpdateThreshold=1.25 at timescale 8) have it sliding a
// large part of the time, and a cascade compared with an exact sun then redraws on every frame of every slide. The clock
// measures the slide length from consecutive progress steps and the frame time, smoothed; new slides, snaps (t = 1) and
// stalled frames give no sample.
struct SunSlideClock {
    float lastProgress{-1.0f};
    float seconds{0.0f};  // smoothed slide length; 0 until measured
    void Observe(float progress, float frameMs) noexcept {
        const float step = progress - lastProgress;
        if (lastProgress >= 0.0f && progress < 1.0f && step > 0.0f && frameMs > 0.0f && std::isfinite(step)) {
            const float slide = frameMs / 1000.0f / step;
            if (slide > 0.05f && slide < 600.0f) seconds = seconds > 0.0f ? seconds + (slide - seconds) * 0.2f : slide;
        }
        lastProgress = std::isfinite(progress) ? progress : -1.0f;
    }
    // Slides of at least `minSeconds` (3: vanilla's are 1 s, so the rule never engages without a slowed sun).
    [[nodiscard]] bool Slow(float minSeconds) const noexcept { return seconds >= minSeconds; }
};
// The sun turn kept cascades may wait through next to a smoothed sun (Sun Shadow Sync Fix by name, SmoothSunDetector by its
// behaviour): less than a texel of the middle and far cascades.
inline constexpr float smoothSunTurnDegrees = 0.05f;
// SunSlideTolerance (on by default since 2026-11-18, lab SunSlide before): the game's own one-second sun slides get that tolerance
// too (Draw Calls Reducer's default), so a kept cascade waits through a slide until the sun has turned smoothSunTurnDegrees. Only
// with CadenceMaxSunTurn=0 (`automatic`; -1 keeps every compare exact) and while no other rule has set a limit (`minSunCosine` still
// 1): Sun Shadow Sync Fix, a positive CadenceMaxSunTurn, a slowed or a smoothed sun keep theirs. `tolerance` is the option mask's
// SunTurnTolerance bit, `wanted` the INI switch (and, in the lab, its A/B arm).
[[nodiscard]] inline bool SunSlideApplies(bool tolerance, bool automatic, bool wanted, float minSunCosine) noexcept {
    return tolerance && automatic && wanted && minSunCosine >= 1.0f;
}
// A smoothed sun, told by its behaviour (2026-11-13). The game replaces the sun's shadow target (light +0x200) only when the sun
// has moved fSunUpdateThreshold (0.5 degrees by default) away from it, then slides to it; between those steps the target stays
// exactly where it is. Mods that make the shadows follow the sun (Fusion Shaders' Smooth Sun Shadows writes the live sun into
// +0x200 and +0x210 with the blend at 1 before every fit; Sun Shadow Sync Fix turns it every frame) move the target a tiny bit on
// almost every frame instead, and a kept cascade compared exactly then redraws on every frame. Fed the target once per sun update:
// a frame whose target moved by more than nothing and less than `limitDegrees` is a tiny turn. The detector engages once at
// least `engageTurns` of the last `window` frames were tiny turns, and lets go when fewer than `releaseTurns` were. A game sun
// only ever steps (by the threshold, far above the limit) or stands still; its slides move the blended direction, not the target,
// so it never makes a tiny turn and a low threshold carries no risk of a false engage. The threshold also takes a smoothed
// direction held for 4 frames (the hold Fusion recommends beside our far cascade: 16 of 64): above about 80 fps the far
// cascade's 50 ms age lasts longer than 4 frames, and an exact compare would redraw it at every step of such a hold.
class SmoothSunDetector {
public:
    static constexpr std::uint32_t window = 64, engageTurns = 12, releaseTurns = 4;
    explicit SmoothSunDetector(float limitDegrees = smoothSunTurnDegrees) noexcept
        : limitCosine(std::cos(static_cast<double>(limitDegrees) * 0.017453292519943295)) {}
    // One sun update's target, from `light` (another light starts over). True when it engaged on this frame.
    bool Observe(Vec3 target, std::uintptr_t light) noexcept {
        if (light != owner || !Finite(target)) {
            const bool keep = light == owner;
            Restart();
            owner = light;
            if (keep) return false;  // an unreadable target: the history starts over
        }
        bool tiny = false;
        if (seen && !Exact(previous, target)) {
            const double dot = static_cast<double>(previous.x)*target.x + static_cast<double>(previous.y)*target.y +
                               static_cast<double>(previous.z)*target.z;
            const double lengths = std::sqrt((static_cast<double>(previous.x)*previous.x + static_cast<double>(previous.y)*previous.y +
                                              static_cast<double>(previous.z)*previous.z) *
                                             (static_cast<double>(target.x)*target.x + static_cast<double>(target.y)*target.y +
                                              static_cast<double>(target.z)*target.z));
            tiny = lengths > 0 && dot >= limitCosine * lengths;
        }
        if (seen) {
            history = history << 1 | (tiny ? 1u : 0u);
            if (frames < window) ++frames;
        }
        previous = target;
        seen = Finite(target);
        const auto turns = static_cast<std::uint32_t>(std::popcount(history));
        const bool was = engaged;
        if (frames >= window && turns >= engageTurns) engaged = true;
        else if (turns < releaseTurns) engaged = false;
        return engaged && !was;
    }
    [[nodiscard]] bool Engaged() const noexcept { return engaged; }
    // Tiny turns among the last `window` frames.
    [[nodiscard]] std::uint32_t Turns() const noexcept { return static_cast<std::uint32_t>(std::popcount(history)); }
    void Restart() noexcept { history = 0; frames = 0; seen = false; engaged = false; }
private:
    double limitCosine;
    std::uint64_t history{};  // bit i: the frame i updates ago was a tiny turn
    std::uint32_t frames{};   // frames in the history (up to the window)
    Vec3 previous{};
    std::uintptr_t owner{};
    bool seen{}, engaged{};
};
inline float TurnCosine(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    // trace(A^T B) = 1 + 2 cos(angle) for two rotations.
    float trace = 0;
    for (std::size_t i = 0; i < 9; ++i) trace += a[i] * b[i];
    return std::isfinite(trace) ? (trace - 1.0f) * 0.5f : -1.0f;
}
// Cascades whose view-depth range is empty this frame: the end UpdateCamerasI gave them is not past
// the previous cascade's end (Ghidra Combined, 2026-10-23). That happens with 3 splits and
// fDirShadowDistance at or below 3000 (the last cascade), with 4 splits (the engine gives a middle
// cascade the end 1.0), or with 2 splits below 800. The sun shader never selects such a cascade;
// godrays still read its map with its camera, so it is kept like a waiting cascade, not left stale
// (CascadeCadence::StillValid).
inline std::uint32_t EmptyCascades(const std::array<float, 4>& splitEnds, std::uint32_t count) noexcept {
    if (!std::isfinite(splitEnds[0]) || !(splitEnds[0] > 0.0f)) return 0;
    std::uint32_t empty = 0;
    float reached = splitEnds[0];
    for (std::uint32_t i = 1; i < count && i < splitEnds.size(); ++i) {
        if (!std::isfinite(splitEnds[i])) return 0;  // unreadable ends: keep every cascade
        if (!(splitEnds[i] > reached)) empty |= 1u << i;
        reached = std::max(reached, splitEnds[i]);
    }
    return std::isfinite(reached) ? empty : 0;
}
// The kept cascades to redraw because another shadow map drew into their slice of the sun's depth
// array since the last plan. `marked` has one bit per slice of `target`; slots are target << 32 | slice.
inline std::uint32_t RedrawReusedSlices(std::uint32_t kept, const std::array<std::uint64_t, 4>& slots, std::uint32_t count,
                                        std::uint32_t marked, std::uint32_t target) noexcept {
    std::uint32_t redraw = 0;
    for (std::uint32_t i = 0; i < count && i < slots.size(); ++i) {
        const auto slice = slots[i] & 0xFFFFFFFF;
        if ((kept >> i & 1) && (slots[i] >> 32) == target && slice < 32 && (marked >> slice & 1)) redraw |= 1u << i;
    }
    return redraw;
}
// Whether a cascade kept with sun state `kept` may stand for this frame's sun.
inline bool SunWithin(const CadenceSettings& s, Vec3 keptSun, Vec3 keptPrevious, float keptProgress,
                      const CascadeView& view) noexcept {
    if (s.minSunCosine >= 1.0f)
        return Exact(keptSun, view.sun) && Exact(keptPrevious, view.sunPrevious) &&
               std::bit_cast<std::uint32_t>(keptProgress) == std::bit_cast<std::uint32_t>(view.sunBlendProgress);
    const Vec3 a = BlendedSunDirection(keptSun, keptPrevious, keptProgress);
    const Vec3 b = BlendedSunDirection(view.sun, view.sunPrevious, view.sunBlendProgress);
    const double dot = static_cast<double>(a.x)*b.x + static_cast<double>(a.y)*b.y + static_cast<double>(a.z)*b.z;
    const double lengths = std::sqrt((static_cast<double>(a.x)*a.x + static_cast<double>(a.y)*a.y + static_cast<double>(a.z)*a.z) *
                                     (static_cast<double>(b.x)*b.x + static_cast<double>(b.y)*b.y + static_cast<double>(b.z)*b.z));
    return lengths > 0 && dot >= s.minSunCosine * lengths;
}
// Why a cascade that could have waited (its interval not yet up) rendered after all: the first thing that refits a
// waiting cascade and changed (the Diagnostics log counts them).
enum class CadenceRefusal : std::uint8_t { Slot, Cell, Sun, View, Owner, Move, Turn, Count };
class CascadeCadence {
    struct History {
        std::uint64_t frame{};
        Vec3 eye{}, sun{}, sunPrevious{};
        float sunBlendProgress{1.0f};
        std::array<float, 9> rotation{};
        std::array<float, 6> frustum{};
        bool orthographic{};
        std::uintptr_t light{}, camera{}, accumulator{};
        std::uintptr_t cell{};
        std::uint64_t slot{};
        bool valid{};
        float splitEnd{};
    };
    std::array<History, 4> history{};
    std::uint32_t count{};
    std::uint64_t frame{};
    std::array<std::uint32_t, static_cast<std::size_t>(CadenceRefusal::Count)> refusals{};
    std::uint32_t Interval(const CadenceSettings& s, const CascadeView& view, std::uint32_t cascade) const noexcept {
        if (cascade == 0) return s.nearInterval;
        if (cascade + 1 == count) return AgedInterval(s.farInterval, s.farMaxAgeMs, view.frameMs, s.maxAgeFrames);
        if (cascade + 2 == count) return AgedInterval(s.midInterval, s.midMaxAgeMs, view.frameMs, s.maxAgeFrames);
        return 1;
    }
    static bool Usable(const CascadeView& view) noexcept {
        if (!Finite(view.sun) || !Finite(view.sunPrevious) || !std::isfinite(view.sunBlendProgress) ||
            view.sunBlendProgress < 0.0f || view.sunBlendProgress > 1.0f) return false;
        for (const float plane : view.frustum) if (!std::isfinite(plane)) return false;
        return true;
    }
    // The first thing that refits a waiting cascade and changed since cascade i's last render (Count: none did).
    // When `coveredMask` has bit i set, FullMapFit's rendered box still covers this frame's turned view frustum slice,
    // so moderate camera turns up to `coveredMinTurnCosine` (default 15 deg) keep the cascade instead of redrawing every 2 deg.
    CadenceRefusal Refused(const CadenceSettings& s, const CascadeView& view, std::uint32_t i,
                           std::uint32_t coveredMask = 0) const noexcept {
        const auto& h = history[i];
        const double moveSquared = static_cast<double>(s.maxMove) * s.maxMove;
        if (!h.valid || h.light != view.light || h.camera != view.cameras[i] || h.accumulator != view.accumulators[i])
            return CadenceRefusal::Owner;
        if (h.slot != view.slots[i]) return CadenceRefusal::Slot;
        if (h.cell != view.cell) return CadenceRefusal::Cell;
        if (!SunWithin(s, h.sun, h.sunPrevious, h.sunBlendProgress, view)) return CadenceRefusal::Sun;
        if (h.frustum != view.frustum || h.orthographic != view.orthographic || SplitEndGrew(h.splitEnd, view.splitEnds[i]))
            return CadenceRefusal::View;
        if (!Finite(view.eye) || !(DistanceSquared(h.eye, view.eye) <= moveSquared)) return CadenceRefusal::Move;
        const bool covered = (coveredMask >> i & 1) != 0;
        const float turnLimit = covered ? std::min(s.minTurnCosine, s.coveredMinTurnCosine) : s.minTurnCosine;
        if (!(TurnCosine(h.rotation, view.rotation) >= turnLimit)) return CadenceRefusal::Turn;
        return CadenceRefusal::Count;
    }
    // Whether cascade i's last render still stands for this view: nothing that refits a waiting cascade changed.
    bool Unchanged(const CadenceSettings& s, const CascadeView& view, std::uint32_t i,
                   std::uint32_t coveredMask = 0) const noexcept {
        return Refused(s, view, i, coveredMask) == CadenceRefusal::Count;
    }
public:
    void Reset() noexcept { history = {}; count = 0; }
    // Called once per sun update, before the cascades accumulate. Returns the cascades
    // to leave out this frame: at most maxWaiting, so the work spreads evenly over frames.
    std::uint32_t Plan(const CadenceSettings& s, const CascadeView& view, std::uint32_t coveredMask = 0) noexcept {
        ++frame;
        if (view.count != count || view.count > history.size()) {
            Reset();
            count = view.count <= history.size() ? view.count : 0;
            return 0;
        }
        if (!Usable(view)) return 0;
        // With more than one cascade allowed to wait, a cascade whose interval ends together
        // with another's may wait one frame more, so the two render on different frames.
        const bool spread = s.maxWaiting > 1;
        std::uint32_t waiting = 0, due = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto interval = Interval(s, view, i);
            const auto& h = history[i];
            if (interval <= 1 || !h.valid) continue;
            const auto age = frame - h.frame;
            if (age > interval || (age == interval && !spread)) continue;
            if (const auto why = Refused(s, view, i, coveredMask); why != CadenceRefusal::Count) {
                ++refusals[static_cast<std::size_t>(why)];
                continue;
            }
            (age == interval ? due : waiting) |= 1u << i;
        }
        // Of the cascades due together, the nearest renders and the others wait their extra frame.
        waiting |= due & (due - 1);
        // Keep the cascades rendered most recently; on a tie, the farther one.
        while (static_cast<std::uint32_t>(std::popcount(waiting)) > s.maxWaiting) {
            std::uint32_t oldest = count;
            for (std::uint32_t i = 0; i < count; ++i)
                if ((waiting >> i & 1) && (oldest == count || history[i].frame < history[oldest].frame)) oldest = i;
            waiting &= ~(1u << oldest);
        }
        return waiting;
    }
    // Whether the next frame (frame + 1) is scheduled to redraw at least one middle or far cascade.
    // Used by RainOcclusion phase alignment so rain queries/renders land on light sun frames.
    bool NextHeavy(const CadenceSettings& s, const CascadeView& view) const noexcept {
        if (view.count != count || view.count <= 1 || count > history.size()) return false;
        for (std::uint32_t i = 1; i < count; ++i) {
            const auto interval = Interval(s, view, i);
            const auto& h = history[i];
            if (interval <= 1 || !h.valid) return true;
            if ((frame + 1) - h.frame >= interval) return true;
        }
        return false;
    }
    // Of `candidates` (empty cascades, EmptyCascades), the ones whose last render still stands: an empty cascade keeps
    // its map like a waiting cascade, without an interval but until a move, a turn, a sun change or anything else that
    // refits a waiting one, since godrays read its map with its camera. After Plan, with the same view.
    std::uint32_t StillValid(const CadenceSettings& s, const CascadeView& view, std::uint32_t candidates,
                             std::uint32_t coveredMask = 0) const noexcept {
        if (view.count != count || !Usable(view)) return 0;
        std::uint32_t kept = 0;
        for (std::uint32_t i = 1; i < count; ++i)
            if ((candidates >> i & 1) && Unchanged(s, view, i, coveredMask)) kept |= 1u << i;
        return kept;
    }
    // The refusals counted since the last call (Plan), by CadenceRefusal; resets them.
    std::array<std::uint32_t, static_cast<std::size_t>(CadenceRefusal::Count)> TakeRefusals() noexcept {
        const auto taken = refusals;
        refusals = {};
        return taken;
    }
    // Called after Render with the cascades that actually rendered.
    void Rendered(std::uint32_t mask, const CascadeView& view) noexcept {
        for (std::uint32_t i = 0; i < count && i < history.size(); ++i) {
            if (!(mask >> i & 1)) continue;
            history[i] = {frame, view.eye, view.sun, view.sunPrevious, view.sunBlendProgress,
                          view.rotation, view.frustum, view.orthographic, view.light, view.cameras[i],
                          view.accumulators[i], view.cell, view.slots[i], true, view.splitEnds[i]};
        }
    }
};
// A map and its saved camera are one cache entry. Loads and renderer resets
// invalidate both, even if the native engine reuses all addresses and slot IDs.
template<class CameraState, std::size_t N>
void ResetCascadeHistory(CascadeCadence& cadence, std::array<CameraState, N>& cameras) noexcept {
    cadence.Reset();
    for (auto& camera : cameras) camera.valid = false;
}
// Cascades in [0, count) that were gathered (not skipped) yet omitted from Render's mask,
// so their accumulators must be emptied before the next gather can register into them again.
inline std::uint32_t UnrenderedCascadeMask(std::uint32_t count, std::uint32_t skip, std::uint32_t renderedMask) noexcept {
    const std::uint32_t all = count >= 32 ? ~0u : count ? ((1u << count) - 1u) : 0u;
    return all & ~skip & ~renderedMask;
}
} // namespace fps
