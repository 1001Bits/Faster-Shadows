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
    float maxMove{64.0f};             // game units the view may move since the cascade last drew
    float minTurnCosine{0.99939f};    // cos(2 degrees) of the view rotation since then
    float minSunCosine{0.99999962f};  // cos(0.05 degrees) of the cascade's shadow direction since then; 1: exact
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

// A cascade camera as its map was fitted: world position, world rotation (row-major) and its orthographic
// left/right/top/bottom/near/far.
struct CascadeBox {
    Vec3 origin{};
    std::array<float, 9> rotation{};
    std::array<float, 6> frustum{};
};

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
    std::array<float, maxCascades> splitStarts{};  // view depth at which each cascade starts
    std::array<float, maxCascades> splitEnds{};    // view depth at which each cascade ends; 0 when unknown
    std::array<CascadeBox, maxCascades> boxes{};   // each cascade camera as fitted for the map it just drew
    float shadowDistance{};                        // the sun's shadow distance, where the last cascade ends; 0 when unknown
    float frameMs{};                               // smoothed frame time for the age limits; 0 unknown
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
        if (!std::isfinite(splitEnds[i]) || !(splitEnds[i] > 0.0f)) return 0;
        if (!(splitEnds[i] > reached)) empty |= 1u << i;
        reached = std::max(reached, splitEnds[i]);
    }
    return empty;
}
inline bool SunWithin(float minSunCosine, Vec3 kept, Vec3 now) noexcept {
    if (minSunCosine >= 1.0f) return Exact(kept, now);
    const double dot = static_cast<double>(kept.x) * now.x + static_cast<double>(kept.y) * now.y + static_cast<double>(kept.z) * now.z;
    const double lengths = std::sqrt((static_cast<double>(kept.x) * kept.x + static_cast<double>(kept.y) * kept.y +
                                      static_cast<double>(kept.z) * kept.z) *
                                     (static_cast<double>(now.x) * now.x + static_cast<double>(now.y) * now.y +
                                      static_cast<double>(now.z) * now.z));
    return lengths > 0 && dot >= minSunCosine * lengths;
}

// How far each corner of the view's depth slice of a cascade (near/far x bottom/top x left/right) reaches past each side of a
// cascade box (near, far, left, right, bottom, top); negative inside. All NaN when a corner cannot be placed.
using SliceOverflow = std::array<double, 48>;
inline bool BoxKnown(const CascadeBox& box) noexcept {
    const auto& f = box.frustum;
    for (const float v : f)
        if (!std::isfinite(v)) return false;
    return f[1] > f[0] && f[2] > f[3] && f[5] > f[4];
}
inline SliceOverflow Overflow(const CascadeView& view, std::uint32_t cascade, const CascadeBox& box) noexcept {
    SliceOverflow over{};
    std::size_t at = 0;
    const auto& r = view.rotation;  // the view camera looks along its first column, up its second, right its third
    const auto& b = box.rotation;
    const auto& f = box.frustum;
    for (const float depth : {view.splitStarts[cascade], view.splitEnds[cascade]}) {
        for (const float up : {view.frustum[3], view.frustum[2]}) {
            for (const float right : {view.frustum[0], view.frustum[1]}) {
                const double p[3] = {view.eye.x + depth * (static_cast<double>(r[0]) + up * r[1] + right * r[2]) - box.origin.x,
                                     view.eye.y + depth * (static_cast<double>(r[3]) + up * r[4] + right * r[5]) - box.origin.y,
                                     view.eye.z + depth * (static_cast<double>(r[6]) + up * r[7] + right * r[8]) - box.origin.z};
                double inBox[3];
                for (int k = 0; k < 3; ++k) inBox[k] = p[0] * b[k] + p[1] * b[3 + k] + p[2] * b[6 + k];
                const double sides[6] = {f[4] - inBox[0], inBox[0] - f[5], f[0] - inBox[2], inBox[2] - f[1], f[3] - inBox[1], inBox[1] - f[2]};
                for (const double side : sides) {
                    if (!std::isfinite(side)) {
                        over.fill(std::numeric_limits<double>::quiet_NaN());
                        return over;
                    }
                    over[at++] = side;
                }
            }
        }
    }
    return over;
}
// Whether the view's slice of a cascade still lies inside the box its kept map was drawn from. Each corner may reach past a
// side only as far as it did when drawn (the engine's fit can leave a corner outside), plus a thousandth of the box for
// rounding at its edges.
inline bool SliceInside(const CascadeView& view, std::uint32_t cascade, const CascadeBox& box, const SliceOverflow& drawn) noexcept {
    const auto& f = box.frustum;
    const double size[3] = {static_cast<double>(f[5]) - f[4], static_cast<double>(f[1]) - f[0], static_cast<double>(f[2]) - f[3]};
    const auto over = Overflow(view, cascade, box);
    for (std::size_t k = 0; k < over.size(); ++k)
        if (!(over[k] <= std::max(drawn[k], 0.0) + size[k % 6 / 2] * 1e-3)) return false;
    return true;
}

// Why a cascade that could have waited drew after all (the Diagnostics log counts them).
enum class CadenceRefusal : std::uint8_t { Owner, Slot, Cell, Sun, View, Move, Turn, Box, Count };
inline constexpr const char* refusalNames[] = {"owner", "slot", "cell", "sun", "view", "move", "turn", "box"};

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
        CascadeBox box{};
        SliceOverflow overflow{};
        bool boxKnown{};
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
        // A small move or turn can still swing a slice's far corners out of the box its map covers.
        if (h.boxKnown && !view.orthographic && view.splitEnds[i] > view.splitStarts[i] && !SliceInside(view, i, h.box, h.overflow))
            return CadenceRefusal::Box;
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
            // the slice's corners are placed through the frustum's tangents, which an orthographic view does not have
            const bool boxKnown = BoxKnown(view.boxes[i]) && !view.orthographic && view.splitEnds[i] > view.splitStarts[i];
            history[i] = {frame,           view.eye,          view.sun[i], view.rotation,       view.frustum,
                          view.orthographic, view.light,      view.cameras[i], view.accumulators[i], view.cell,
                          view.slots[i],   view.splitEnds[i], view.shadowDistance, view.boxes[i],
                          boxKnown ? Overflow(view, i, view.boxes[i]) : SliceOverflow{}, boxKnown, true};
        }
    }
    void Forget(std::uint32_t mask) noexcept {
        for (std::uint32_t i = 0; i < maxCascades; ++i)
            if (mask >> i & 1) history[i].valid = false;
    }
};
}  // namespace fss
