// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

namespace fss {
struct Vec3 {
    float x{}, y{}, z{};
};
inline bool Finite(Vec3 v) noexcept { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline bool Exact(Vec3 a, Vec3 b) noexcept {
    return std::bit_cast<std::uint32_t>(a.x) == std::bit_cast<std::uint32_t>(b.x) &&
           std::bit_cast<std::uint32_t>(a.y) == std::bit_cast<std::uint32_t>(b.y) &&
           std::bit_cast<std::uint32_t>(a.z) == std::bit_cast<std::uint32_t>(b.z);
}
inline double DistanceSquared(Vec3 a, Vec3 b) noexcept {
    const double x = static_cast<double>(a.x) - b.x, y = static_cast<double>(a.y) - b.y, z = static_cast<double>(a.z) - b.z;
    return x * x + y * y + z * z;
}

// Staggered sun cascades, after Faster Shadows for Fallout 4. Skyrim's BSShadowDirectionalLight culls each cascade in
// Accumulate (one call of the per-cascade cull, ID 100818/107602) and draws it in Render (one call of the per-map render,
// 100820/107604, for the volumetric-light map and one for the cascade). The per-map render computes the cascade's
// world-to-shadow matrix (descriptor +0x00) after drawing, so a cascade whose cull and both renders are left out keeps its
// depth slice and the matrix that drew it. The nearest cascade draws every frame unless NearCascadeInterval says otherwise;
// a kept cascade draws anyway after a long gap, a move, a turn, a sun change, a new cell or another owner.
struct CadenceSettings {
    std::uint32_t midInterval{2}, farInterval{4};
    std::uint32_t nearInterval{1};
    std::uint32_t maxWaiting{2};  // cascades that may keep their map in the same frame
    // At high frame rates a kept middle or far cascade may wait up to this long instead of only its frame interval.
    float midMaxAgeMs{25}, farMaxAgeMs{50};
    // The nearest cascade (interval 1) may skip every other frame while two frames fit in this many ms (0: never). Its waits
    // do not take the middle and far cascades' places under maxWaiting.
    float nearMaxAgeMs{0};
    // Cascades between the nearest and the middle one (iNumSplits 4: the second), otherwise drawn every frame: the same
    // rule as nearMaxAgeMs (0: every frame).
    float innerMaxAgeMs{0};
    std::uint32_t maxAgeFrames{32};
    float maxMove{64.0f};                 // game units the view may move since the cascade last drew
    float minTurnCosine{0.99939f};        // cos(2 degrees) of the view rotation since then
    double minSunCosine{0.9999996192282495};  // cos(0.05 degrees) of the cascade's shadow direction since then; 1: exact
};
// Smooth frame pacing: the far cascade keeps the middle cascade's interval and only one cascade waits per frame.
inline CadenceSettings SmoothPacing(CadenceSettings s) noexcept {
    if (s.midInterval >= 2) s.farInterval = s.midInterval;
    s.maxWaiting = 1;
    return s;
}
// The CrunchyBiscuit007 setting (named after the player who asked for it on Nexus): smooth pacing with the nearest cascade
// every other frame too. With 2 splits the near and far cascades take turns, so every frame draws one of them.
inline CadenceSettings CrunchyBiscuit007(CadenceSettings s) noexcept {
    s = SmoothPacing(s);
    if (s.nearInterval < 2) s.nearInterval = 2;
    return s;
}

inline constexpr std::uint32_t maxCascades = 4;

struct CascadeView {
    Vec3 eye{};
    std::array<float, 9> rotation{};  // view camera world rotation, row-major
    std::array<float, 6> frustum{};   // view camera left/right/top/bottom/near/far
    bool orthographic{};
    std::uintptr_t light{};
    std::array<std::uintptr_t, maxCascades> cameras{}, accumulators{};
    std::array<Vec3, maxCascades> sun{};  // each cascade camera's view axis (the shadow direction it was fitted with)
    std::uintptr_t cell{};
    std::array<std::uint64_t, maxCascades> slots{};  // render target << 32 | slice, per cascade
    std::uint32_t count{};
    std::array<float, maxCascades> splitEnds{};  // view depth at which each cascade ends; 0 when unknown
    float shadowDistance{};                      // the sun's shadow distance, where the last cascade ends; 0 when unknown
    float frameMs{};                             // smoothed frame time for the age limits; 0 unknown
    std::uint32_t actorRecededMask{};            // cascades with a tracked skinned actor that moved deeper along the sun
};

inline std::uint32_t AgedInterval(std::uint32_t frames, float maxAgeMs, float frameMs, std::uint32_t cap) noexcept {
    if (!(maxAgeMs > 0.0f) || !(frameMs > 0.0f) || frames <= 1) return frames;
    const float fit = maxAgeMs / frameMs;
    const auto aged = fit >= static_cast<float>(cap) ? cap : static_cast<std::uint32_t>(fit);
    return aged > frames ? aged : frames;
}
// A mod that raises the shadow distance at run time moves a cascade's end outwards; a kept map would then leave the new band
// without shadows. Ends that moved in are harmless.
inline bool SplitEndGrew(float drawn, float now) noexcept {
    return std::isfinite(drawn) && std::isfinite(now) && drawn > 0.0f && now > drawn * 1.02f;
}
// Whether the view camera's projection changed. Improved Camera moves the near plane at run time; past the nearest cascade
// that changes nothing a kept map covers, so it counts there only.
inline bool FrustumDiffers(const std::array<float, 6>& drawn, const std::array<float, 6>& now, bool nearCounts) noexcept {
    for (std::size_t k = 0; k < drawn.size(); ++k)
        if ((k != 4 || nearCounts) && drawn[k] != now[k]) return true;
    return false;
}
inline float TurnCosine(const std::array<float, 9>& a, const std::array<float, 9>& b) noexcept {
    float trace = 0;  // trace(A^T B) = 1 + 2 cos(angle)
    for (std::size_t i = 0; i < 9; ++i) trace += a[i] * b[i];
    return std::isfinite(trace) ? (trace - 1.0f) * 0.5f : -1.0f;
}
// Cascades whose view-depth range is empty this frame: their end is not past the previous cascade's end.
inline std::uint32_t EmptyCascades(const std::array<float, maxCascades>& splitEnds, std::uint32_t count) noexcept {
    std::uint32_t empty = 0;
    if (!(splitEnds[0] > 0.0f) || !std::isfinite(splitEnds[0])) return 0;
    float reached = splitEnds[0];
    for (std::uint32_t i = 1; i < count && i < splitEnds.size(); ++i) {
        if (!std::isfinite(splitEnds[i]) || !(splitEnds[i] > 0.0f)) break;
        if (!(splitEnds[i] > reached)) empty |= 1u << i;
        reached = std::max(reached, splitEnds[i]);
    }
    return empty;
}
inline bool SunWithin(double minSunCosine, Vec3 kept, Vec3 now) noexcept {
    if (minSunCosine >= 1.0) return Exact(kept, now);
    const double dot = static_cast<double>(kept.x) * now.x + static_cast<double>(kept.y) * now.y + static_cast<double>(kept.z) * now.z;
    const double lengths = std::sqrt((static_cast<double>(kept.x) * kept.x + static_cast<double>(kept.y) * kept.y +
                                      static_cast<double>(kept.z) * kept.z) *
                                     (static_cast<double>(now.x) * now.x + static_cast<double>(now.y) * now.y +
                                      static_cast<double>(now.z) * now.z));
    return lengths > 0 && dot >= minSunCosine * lengths;
}
// True when an actor moved deeper along the sun direction (away from the sun) since a cascade drew, where its stale depth
// in a kept map would self-shadow its sunlit back.
inline bool ActorReceded(Vec3 drawn, Vec3 now, Vec3 sun, float minAdvance) noexcept {
    if (!(minAdvance >= 0.0f) || !Finite(drawn) || !Finite(now) || !Finite(sun)) return false;
    const double len2 = static_cast<double>(sun.x) * sun.x + static_cast<double>(sun.y) * sun.y + static_cast<double>(sun.z) * sun.z;
    if (!(len2 > 0.0)) return false;
    const double dx = static_cast<double>(now.x) - drawn.x, dy = static_cast<double>(now.y) - drawn.y,
                 dz = static_cast<double>(now.z) - drawn.z;
    return dx * sun.x + dy * sun.y + dz * sun.z > static_cast<double>(minAdvance) * std::sqrt(len2);
}

// Why a cascade that could have waited drew after all (the Diagnostics log counts them).
enum class CadenceRefusal : std::uint8_t { Owner, Slot, Cell, Sun, View, Move, Turn, Actor, Count };
inline constexpr const char* refusalNames[] = {"owner", "slot", "cell", "sun", "view", "move", "turn", "actor"};

class CascadeCadence {
    struct History {
        std::uint64_t frame{};
        Vec3 eye{}, sun{};
        std::array<float, 9> rotation{};
        std::array<float, 6> frustum{};
        bool orthographic{};
        std::uintptr_t light{}, camera{}, accumulator{}, cell{};
        std::uint64_t slot{};
        float splitEnd{}, shadowDistance{};
        bool valid{};
    };
    std::array<History, maxCascades> history{};
    std::uint32_t count{};
    std::uint64_t frame{};
    std::array<std::uint32_t, static_cast<std::size_t>(CadenceRefusal::Count)> refusals{};

    std::uint32_t Interval(const CadenceSettings& s, const CascadeView& view, std::uint32_t cascade) const noexcept {
        if (cascade == 0) return NearInterval(s, view);
        if (cascade + 1 == count) return AgedInterval(s.farInterval, s.farMaxAgeMs, view.frameMs, s.maxAgeFrames);
        if (cascade + 2 == count) return AgedInterval(s.midInterval, s.midMaxAgeMs, view.frameMs, s.maxAgeFrames);
        return CappedInterval(s.innerMaxAgeMs, view);
    }
    static std::uint32_t CappedInterval(float maxAgeMs, const CascadeView& view) noexcept {
        if (!(maxAgeMs > 0.0f) || !(view.frameMs > 0.0f)) return 1;
        return 2.0f * view.frameMs <= maxAgeMs ? 2 : 1;
    }
    static std::uint32_t NearInterval(const CadenceSettings& s, const CascadeView& view) noexcept {
        return s.nearInterval >= 2 ? s.nearInterval : CappedInterval(s.nearMaxAgeMs, view);
    }
    // Cascades whose waits come from an age cap (one frame at most); they do not count under maxWaiting.
    std::uint32_t CappedMask(const CadenceSettings& s) const noexcept {
        std::uint32_t mask = s.nearInterval < 2 ? 1u : 0u;
        for (std::uint32_t i = 1; i + 2 < count; ++i) mask |= 1u << i;
        return mask;
    }
    static bool Usable(const CascadeView& view) noexcept {
        for (const float plane : view.frustum)
            if (!std::isfinite(plane)) return false;
        for (std::uint32_t i = 0; i < view.count && i < maxCascades; ++i)
            if (!Finite(view.sun[i])) return false;
        return Finite(view.eye);
    }
    CadenceRefusal Refused(const CadenceSettings& s, const CascadeView& view, std::uint32_t i) const noexcept {
        const auto& h = history[i];
        if (!h.valid || h.light != view.light || h.camera != view.cameras[i] || h.accumulator != view.accumulators[i])
            return CadenceRefusal::Owner;
        if (h.slot != view.slots[i]) return CadenceRefusal::Slot;
        if (h.cell != view.cell) return CadenceRefusal::Cell;
        if (!SunWithin(s.minSunCosine, h.sun, view.sun[i])) return CadenceRefusal::Sun;
        if (FrustumDiffers(h.frustum, view.frustum, i == 0) || h.orthographic != view.orthographic || SplitEndGrew(h.splitEnd, view.splitEnds[i]) ||
            (i + 1 == count && SplitEndGrew(h.shadowDistance, view.shadowDistance)))
            return CadenceRefusal::View;
        const double moveSquared = static_cast<double>(s.maxMove) * s.maxMove;
        if (!(DistanceSquared(h.eye, view.eye) <= moveSquared)) return CadenceRefusal::Move;
        if (!(TurnCosine(h.rotation, view.rotation) >= s.minTurnCosine)) return CadenceRefusal::Turn;
        if (view.actorRecededMask >> i & 1) return CadenceRefusal::Actor;
        return CadenceRefusal::Count;
    }

public:
    void Reset() noexcept {
        history = {};
        count = 0;
    }
    [[nodiscard]] std::uint32_t Count() const noexcept { return count; }
    [[nodiscard]] bool Valid(std::uint32_t i) const noexcept { return i < maxCascades && history[i].valid; }
    // Once per sun update, before the cascades cull. Returns the cascades to leave out this frame: at most maxWaiting.
    std::uint32_t Plan(const CadenceSettings& s, const CascadeView& view) noexcept {
        ++frame;
        if (view.count != count || view.count > maxCascades) {
            Reset();
            count = view.count <= maxCascades ? view.count : 0;
            return 0;
        }
        if (!Usable(view)) return 0;
        // With more than one cascade allowed to wait, a cascade whose interval ends together with another's may wait one
        // frame more, so the two draw on different frames.
        const bool spread = s.maxWaiting > 1;
        std::uint32_t waiting = 0, due = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto interval = Interval(s, view, i);
            const auto& h = history[i];
            if (interval <= 1 || !h.valid) continue;
            const auto age = frame - h.frame;
            if (age > interval || (age == interval && !spread)) continue;
            if (const auto why = Refused(s, view, i); why != CadenceRefusal::Count) {
                ++refusals[static_cast<std::size_t>(why)];
                continue;
            }
            (age == interval ? due : waiting) |= 1u << i;
        }
        waiting |= due & (due - 1);  // of the cascades due together, the nearest draws and the others wait their extra frame
        const std::uint32_t nearFree = waiting & CappedMask(s);  // age-capped waits are not counted
        while (static_cast<std::uint32_t>(std::popcount(waiting & ~nearFree)) > s.maxWaiting) {
            std::uint32_t oldest = count;  // keep the cascades drawn most recently; on a tie, the farther one
            for (std::uint32_t i = 0; i < count; ++i)
                if (((waiting & ~nearFree) >> i & 1) && (oldest == count || history[i].frame < history[oldest].frame)) oldest = i;
            waiting &= ~(1u << oldest);
        }
        return waiting;
    }
    // Of `candidates` (empty cascades), the ones whose last draw still stands: kept like a waiting cascade, without an
    // interval, until anything that refits a waiting one changes. After Plan, with the same view.
    std::uint32_t StillValid(const CadenceSettings& s, const CascadeView& view, std::uint32_t candidates) const noexcept {
        if (view.count != count || !Usable(view)) return 0;
        std::uint32_t kept = 0;
        for (std::uint32_t i = 1; i < count; ++i)
            if ((candidates >> i & 1) && Refused(s, view, i) == CadenceRefusal::Count) kept |= 1u << i;
        return kept;
    }
    std::array<std::uint32_t, static_cast<std::size_t>(CadenceRefusal::Count)> TakeRefusals() noexcept {
        const auto taken = refusals;
        refusals = {};
        return taken;
    }
    // After a cascade drew, with the view of the frame it drew in.
    void Rendered(std::uint32_t mask, const CascadeView& view) noexcept {
        for (std::uint32_t i = 0; i < count && i < maxCascades; ++i) {
            if (!(mask >> i & 1)) continue;
            history[i] = {frame,           view.eye,          view.sun[i], view.rotation,       view.frustum,
                          view.orthographic, view.light,      view.cameras[i], view.accumulators[i], view.cell,
                          view.slots[i],   view.splitEnds[i], view.shadowDistance, true};
        }
    }
    void Forget(std::uint32_t mask) noexcept {
        for (std::uint32_t i = 0; i < maxCascades; ++i)
            if (mask >> i & 1) history[i].valid = false;
    }
};
}  // namespace fss
