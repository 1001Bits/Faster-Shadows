// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

namespace fps {
// Lamp shadow reuse (LampShadowReuse): a shadowed lamp's maps are culled and drawn into the sun's depth array
// (slices 0 and 1) every frame and read at once by its light pass, so nothing survives to the next frame. A lamp
// whose maps would come out the same keeps a copy and puts it back instead of culling and drawing again.
// What makes them the same: each map camera's world rotation, translation, scale and frustum (the values only:
// the structures' padding and the rotation rows' fourth lane hold leftovers), the light's radius and map count
// (LampSnapshot), and casters that did not move. Hanging and flickering lamps sway a little every frame (seen
// 2026-10-27: a rotation element 0.72195 -> 0.72188 between two renders), so "the same" allows a small tolerance
// (LampTolerance) against the render that was copied; the caller puts that render's camera back on a reused frame,
// so the projection the light pass reads matches the copy. The decision is pure so it can be tested; the caller
// reads the engine.
inline constexpr std::size_t lampMaxMaps = 2, lampMapFloats = 19, lampMapBytes = 80;  // 9+3+1+6 floats, ortho byte
struct LampSnapshot {
    std::array<std::byte, lampMaxMaps*lampMapBytes+8> bytes{};
    friend bool operator==(const LampSnapshot& a, const LampSnapshot& b) noexcept {
        return std::memcmp(a.bytes.data(), b.bytes.data(), a.bytes.size()) == 0;
    }
};
// Skip: the lamp lights nothing this frame (SkipOffscreen below): no cull, no draw, its copy and history kept as they were.
enum class LampPlan : std::uint8_t { Render, Reuse, SplitBuild, SplitReuse, Skip };
// How far a lamp may drift from its copy: rotation matrix elements (0.002 is about 0.1 degree), translation in game
// units, frustum values relative, radius relative. Scale, the ortho flag and the map count must match.
struct LampTolerance {
    float rotation{0.002f}, translation{1.0f}, frustum{0.001f}, radius{0.01f};
};
struct LampRules {
    std::uint32_t interval{4};      // a reused lamp still culls and draws every interval-th frame it is in view
    std::uint64_t maxIdleMs{250};   // after this long out of view its copy is not trusted (the scene may have changed)
    LampTolerance tolerance{};
    // A lamp whose last full draw saw nothing moving (characters aside: they are drawn on top of the copy or redraw the
    // lamp when they move, and moved objects of the copy redraw it) culls and draws only every stillInterval-th frame.
    // The refresh then only catches what nothing follows: an object placed or spawned in its reach, a static one
    // removed. (Lab 2026-11-01, Fort Hagen under Wasteland Illumination: a full lamp costs about 0.6 ms of the render
    // thread, a reused one 0.04 ms; with every lamp refreshed every 4th frame the refreshes were most of the lamps' cost.)
    std::uint32_t stillInterval{16};
    // Refresh ages (LampAge, 1.0.8): a stale shadow is noticed in time, not frames, and at 100 FPS the frame counts above
    // redraw a lamp every 40 and 160 ms where a 60 FPS player gets 67 and 267 ms. With these set and the frame time known,
    // a reused lamp waits as many frames as fit in its age, never fewer than its frame count and at most maxAgeFrames.
    // 0: the frame counts alone.
    float refreshMs{0.0f}, stillRefreshMs{0.0f};
    float frameMs{0.0f};  // the lamp loop's smoothed frame time; 0 unknown (the frame counts alone)
    // Lab GpuBoundLamps (2026-11-18): while the graphics card limits the frame, every reused lamp's interval is stretched this many
    // times (with its own LampCoverage stretch, at most maxAgeFrames); 1 otherwise.
    std::uint32_t gpuStretch{1};
    std::uint32_t maxAgeFrames{64};
};
// RefreshByTime: the age a frame count stands for, what it lasts at 60 FPS (so frame counts set below the defaults keep
// their own waits there, review 2026-11-10).
inline float LampAgeOf(std::uint32_t frames) noexcept { return static_cast<float>(frames)*(1000.0f/60.0f); }
// The lamp loop's frame time, smoothed: what the refresh ages are sized with. The first eight frames after a start or a
// gap (a load, a menu, a stretch without lamps) settle quickly and are not used, so one odd first frame never sizes a
// wait; after that a long frame counts as twice the average at most, so a hitch does not shorten every lamp's wait.
struct LampFrameTime {
    static constexpr std::uint32_t settle = 8;
    double ms{};
    std::uint32_t samples{};
    void Sample(double delta) noexcept {
        if (!(delta > 0.0) || delta > 250.0) {
            *this = {};
        } else if (samples < settle) {
            ms = samples ? ms+(delta-ms)*0.5 : delta;
            ++samples;
        } else {
            ms += (std::min(delta, ms*2.0)-ms)*0.1;
        }
    }
    float Settled() const noexcept { return samples >= settle ? static_cast<float>(ms) : 0.0f; }  // 0: not yet
};
// A refresh interval under an age: its frame count, or as many frames as fit in maxAgeMs at this frame time, whichever is
// longer, at most `cap` (as CascadeCadence.h AgedInterval).
inline std::uint32_t LampAgedInterval(std::uint32_t frames, float maxAgeMs, float frameMs, std::uint32_t cap) noexcept {
    if (!(maxAgeMs > 0.0f) || !(frameMs > 0.0f) || frames <= 1) return frames;
    const float fit = maxAgeMs / frameMs;
    const auto aged = fit >= static_cast<float>(cap) ? cap : static_cast<std::uint32_t>(fit);
    return aged > frames ? aged : frames;
}
// The first value of `now` outside the tolerance of `before` (byte offset into the snapshot), or -1 when within it.
inline std::ptrdiff_t LampDrift(const LampSnapshot& before, const LampSnapshot& now, const LampTolerance& t) noexcept {
    const auto value = [](const LampSnapshot& s, std::size_t offset) { float v{}; std::memcpy(&v, s.bytes.data()+offset, 4); return v; };
    const auto relative = [](float a, float b, float limit) {
        if (!std::isfinite(a) || !std::isfinite(b)) return false;
        const float scale = std::max(std::abs(a), std::abs(b));
        return std::abs(a-b) <= limit*(scale > 1.0f ? scale : 1.0f);
    };
    for (std::size_t map = 0; map < lampMaxMaps; ++map) {
        const std::size_t base = map*lampMapBytes;
        for (std::size_t field = 0; field < lampMapFloats; ++field) {
            const auto offset = base+field*4;
            const float a = value(before, offset), b = value(now, offset);
            const bool within = field < 9 ? std::abs(a-b) <= t.rotation :
                                field < 12 ? std::abs(a-b) <= t.translation :
                                field == 12 ? std::abs(a-b) <= 1e-4f : relative(a, b, t.frustum);
            if (!within || !std::isfinite(a) || !std::isfinite(b)) return static_cast<std::ptrdiff_t>(offset);
        }
        if (before.bytes[base+lampMapFloats*4] != now.bytes[base+lampMapFloats*4]) return static_cast<std::ptrdiff_t>(base+lampMapFloats*4);
    }
    const std::size_t tail = lampMaxMaps*lampMapBytes;
    const float a = value(before, tail), b = value(now, tail);
    if (!relative(a, b, t.radius)) return static_cast<std::ptrdiff_t>(tail);
    if (std::memcmp(before.bytes.data()+tail+4, now.bytes.data()+tail+4, 4) != 0) return static_cast<std::ptrdiff_t>(tail+4);
    return -1;
}
// Whether a followed object's world rotation (row-major 3x3) turned beyond `tolerance` in any element since the copy was
// made (1.0.8). A fan or a wheel turning in place keeps its bound, which alone was compared before; a NaN counts as turned.
inline bool LampTurned(const std::array<float, 9>& then, const std::array<float, 9>& now, float tolerance) noexcept {
    for (std::size_t i = 0; i < then.size(); ++i)
        if (!(std::abs(now[i]-then[i]) <= tolerance)) return true;
    return false;
}
inline bool LampSame(const LampSnapshot& before, const LampSnapshot& now, const LampTolerance& t) noexcept {
    return LampDrift(before, now, t) < 0;
}
// One lamp's history (render thread only).
struct LampHistory {
    LampSnapshot snapshot{};  // of its last render
    bool rendered{};          // snapshot is set
    bool cached{};            // a copy of the last render exists
    bool moved{};             // the last render drew a caster that moves (skinned, or moved this frame)
    bool split{};             // the copy holds only the unmoving casters (SplitMovingCasters)
    bool movers{true};        // its last kept render drew something moving besides characters (refreshes every interval)
    std::uint32_t sinceRender{};  // reused frames since its last full draw
    std::uint32_t progress{};     // how far through its interval it is, in parts of lampTurn (LampStep)
    std::uint64_t lastVisit{};
    // Lab LampBudget and LampQueue (LampSchedule): reused frames since its refresh fell due. Only a schedule's wait reuses a
    // due lamp, so without one it stays 0.
    std::uint32_t waited{};
    // Lab LampCoverage: its refresh interval is stretched this many times (small or far on screen); 1 without it.
    std::uint32_t stretch{1};
};
// A refresh interval stretched `stretch` times (lab LampCoverage): at most `cap` frames, never fewer than it was.
inline std::uint32_t LampStretched(std::uint32_t interval, std::uint32_t stretch, std::uint32_t cap) noexcept {
    if (stretch <= 1 || interval <= 1) return interval;
    const auto longer = static_cast<std::uint64_t>(interval)*stretch;
    return longer >= cap ? std::max(interval, cap) : static_cast<std::uint32_t>(longer);
}
// Frames between a lamp's full draws: still lamps wait longer (LampRules::stillInterval). An interval of 1 reuses nothing.
inline std::uint32_t LampInterval(const LampHistory& lamp, const LampRules& rules) noexcept {
    if (rules.interval <= 1) return 1;
    const auto moving = LampAgedInterval(rules.interval, rules.refreshMs, rules.frameMs, rules.maxAgeFrames);
    const auto stretch = lamp.stretch * (rules.gpuStretch > 1 ? rules.gpuStretch : 1);
    if (lamp.movers) return LampStretched(moving, stretch, rules.maxAgeFrames);
    // A still interval no longer than the moving one (the workshop's build mode) takes no still age either.
    const auto still = rules.stillInterval > rules.interval ?
        LampAgedInterval(rules.stillInterval, rules.stillRefreshMs, rules.frameMs, rules.maxAgeFrames) : rules.interval;
    return LampStretched(std::max(moving, still), stretch, rules.maxAgeFrames);
}
// Refresh progress (1.0.8). A reused lamp draws in full once per interval. Until 1.0.7 it counted its frames against a
// constant interval, and lamps spread over the interval stayed spread. With refresh ages the interval follows the frame
// time: counted in frames, every lamp past a shorter interval drew on the same frame and stayed in step from then on
// (review 2026-11-10: 20 lamps on 3 frames after 20 seconds at 120 FPS, all 20 on one after a single long frame). So each
// reused frame adds its own share of the interval instead, one interval-th of a turn at that frame's interval; the lamp
// draws when the next frame would complete the turn, and what is over stays with it. Lamps a part of a turn apart stay
// that far apart whatever the interval does, and a shorter interval brings forward only the lamps nearest their turn.
// With a constant interval this is the frame count it was.
inline constexpr std::uint32_t lampTurn = 1u << 30;
inline std::uint32_t LampStep(const LampHistory& lamp, const LampRules& rules) noexcept {
    const auto interval = LampInterval(lamp, rules);
    return interval <= 1 ? lampTurn : (lampTurn+interval-1)/interval;  // rounded up: a constant interval comes out exact
}
// Whether a reused lamp's full draw is due on this frame.
inline bool LampDue(const LampHistory& lamp, const LampRules& rules) noexcept {
    return lamp.progress >= lampTurn-LampStep(lamp, rules);
}
inline LampPlan PlanLamp(const LampHistory& lamp, const LampSnapshot& now, std::uint64_t tick, const LampRules& rules) noexcept {
    if (!lamp.cached || lamp.moved || !LampSame(lamp.snapshot, now, rules.tolerance)) return LampPlan::Render;
    if (tick - lamp.lastVisit > rules.maxIdleMs) return LampPlan::Render;
    if (LampDue(lamp, rules)) return LampPlan::Render;
    return LampPlan::Reuse;
}
// SplitMovingCasters: a lamp whose maps would come out the same but whose casters include moving ones (characters,
// moving objects) keeps a copy of its unmoving casters only. SplitBuild draws those, takes the copy and draws the
// moving casters on top; SplitReuse puts that copy back and draws only the moving casters on top. The lamp still culls
// on both (its moving casters' places change), draws in full every interval-th frame like a reused lamp, and goes back
// to Render when it changes beyond the tolerance or after a long absence. When the moving casters leave, the split copy
// is a whole one again and PlanLamp reuses it.
inline LampPlan PlanLampSplit(const LampHistory& lamp, const LampSnapshot& now, std::uint64_t tick, const LampRules& rules) noexcept {
    const auto plan = PlanLamp(lamp, now, tick, rules);
    if (plan == LampPlan::Reuse || !lamp.rendered || !lamp.moved || !LampSame(lamp.snapshot, now, rules.tolerance) ||
        tick - lamp.lastVisit > rules.maxIdleMs || LampInterval(lamp, rules) <= 1)
        return plan;
    return lamp.cached && lamp.split && !LampDue(lamp, rules) ? LampPlan::SplitReuse : LampPlan::SplitBuild;
}
// Whether the render just made should be copied: only a second render within the tolerance of the one before and
// without moving casters, so a lamp that moves or keeps moving casters never pays for copies it would not reuse.
inline bool KeepLampRender(const LampHistory& lamp, const LampSnapshot& now, bool moved, const LampTolerance& t = {}) noexcept {
    return !moved && lamp.rendered && LampSame(lamp.snapshot, now, t);
}
// After a render; `kept` says a copy of it now exists. `phase` spreads lamps that settle together over the interval,
// so they do not all render again on the same frame; a lamp whose refresh was due keeps what it was over its turn, so
// lamps stay as far apart as they were (LampStep). The render was a whole one: a split build marks its copy as split
// afterwards (a split copy kept through a whole render would put back characters, or an old pose, audit 2026-11-02).
// A lamp a lab schedule made wait (LampHistory::waited) starts its next interval at this render.
inline void LampRendered(LampHistory& lamp, const LampSnapshot& now, bool moved, bool kept, std::uint32_t phase,
                         const LampRules& rules) noexcept {
    const bool fresh = kept && !lamp.cached;
    // The caller sets `movers` for this render first.
    const bool due = kept && lamp.cached && lamp.waited == 0 && LampDue(lamp, rules);
    lamp.waited = 0;
    lamp.snapshot = now;
    lamp.rendered = true;
    lamp.moved = moved;
    lamp.cached = kept;
    lamp.split = false;
    const auto interval = LampInterval(lamp, rules);
    const auto step = LampStep(lamp, rules);
    lamp.sinceRender = fresh && interval > 1 ? phase % (interval-1) : 0;
    lamp.progress = fresh && interval > 1 ? lamp.sinceRender*step : due && interval > 1 ? lamp.progress+step-lampTurn : 0;
}
// A reused frame. A due lamp is reused only while a lab schedule makes it wait (LampSchedule): that frame counts as waited.
inline void LampReused(LampHistory& lamp, const LampRules& rules) noexcept {
    lamp.waited = LampDue(lamp, rules) ? lamp.waited+1 : 0;
    ++lamp.sinceRender;
    lamp.progress = std::min(lamp.progress+LampStep(lamp, rules), lampTurn);
}
// A character split's reuse frame (SplitMovingCasters): the copy exists, holds the lamp's unmoving part (split) around
// the same characters (`sameCharacters`), and the lamp is not due its refresh. With an interval of 1 nothing is reused.
inline bool CharacterSplitReusable(const LampHistory& lamp, bool sameCharacters, const LampRules& rules) noexcept {
    return lamp.cached && lamp.split && sameCharacters && LampInterval(lamp, rules) > 1 && !LampDue(lamp, rules);
}

// Lamp refresh scheduling (lab experiments LampBudget and LampQueue, 2026-11-11). With refresh ages the lamps' refreshes
// bunched on some frames: an untimed walk at Fort Hagen had the slowest 1% of frames rise from 18.8 to 21.5 ms. Starfield
// 1.16 draws at most two static lamp maps a frame and refreshes the oldest one only on a frame with room, and shares one
// shadow budget a frame between the sun's cascades (3 units each) and the lamps (a spot map 2): frames that keep cascades
// pay for lamp updates. Fallout 76 lets two lamps a frame do the full cull (iStaticShadowUpdatesPerFrame, a rotating window).
// Here a reused lamp whose copy still stands and whose interval is up (a refresh, LampRefreshOnly) may wait for a turn;
// every other full draw (a new copy, a change beyond the tolerance, a moving caster, characters or followed objects that
// moved, a long absence) goes ahead as before.
// - LampQueue: at most perFrame refreshes a frame, or by default (since 2026-11-14) LampQueueSlots of the frame's lamps, and a refresh
//   waits at most its whole interval past due (two intervals from its last full draw), as Draw Calls Reducer 1.0.7 schedules its own.
// - LampBudget: a frame has `units`; each middle or far sun cascade it redraws costs cascadeCost, each full lamp draw
//   lampCost (forced ones too: they go first); a refresh draws only while what is left pays for it.
// - Both on: both limits hold. The refreshes a frame may take go to the lamps waiting longest past due, then to those oldest
//   in their own intervals (a still lamp 16 frames after its draw at interval 16 is as old as a moving one 4 frames after at
//   interval 4), so a lamp that waited goes first next frame.
// - No lamp waits more than LampMaxWait frames past due: then it draws whatever the limits say (aged).
struct LampScheduleRules {
    bool budget{}, queue{};                               // the experiments on this frame
    std::uint32_t perFrame{0};                            // LampQueue's fixed cap (FPS_BENCH_LAMP_QUEUE_PER_FRAME); 0: `adaptive`
    std::uint32_t adaptive{1};                            // LampQueueSlots of the frame's lamps, set by the caller each frame
    std::uint32_t units{8}, cascadeCost{3}, lampCost{2};  // LampBudget (FPS_BENCH_LAMP_BUDGET, FPS_BENCH_LAMP_CASCADE_COST)
    std::uint32_t latePercent{50}, lateMin{2};            // LampMaxWait (FPS_BENCH_LAMP_MAX_LATE sets both percentages)
    std::uint32_t queueLatePercent{100};                  // LampQueue alone: a whole interval past due
    float maxAgeMs{500.0f};                               // the hard age cap (FPS_BENCH_LAMP_MAX_AGE_MS, 100-2000)
};
// The most frames past due a lamp waits: a share of its interval (latePercent, or queueLatePercent with LampQueue alone), at least
// lateMin.
inline std::uint32_t LampMaxWait(std::uint32_t interval, const LampScheduleRules& rules) noexcept {
    const auto percent = rules.queue && !rules.budget ? rules.queueLatePercent : rules.latePercent;
    const auto share = std::min<std::uint64_t>(static_cast<std::uint64_t>(interval)*percent/100, 0xFFFFFFFFu);
    return std::max(static_cast<std::uint32_t>(share), rules.lateMin);
}
// LampQueue's cap by default (2026-11-14, Draw Calls Reducer 1.0.7's rule: ceil(lamps / interval) + 1). Each cached lamp owes one
// refresh per interval, so a frame owes the sum of 1/interval over the lamps; the cap is that sum rounded up, plus one. The average
// refresh rate is kept and only bursts wait: a fixed two a frame starved Fort Hagen's 24 lamps, which at 4 frames owe 6 a frame.
// `intervals`: the intervals of the frame's lamps that hold copies; 0 or 1 owes a refresh every frame.
inline std::uint32_t LampQueueSlots(std::span<const std::uint32_t> intervals) noexcept {
    double owed = 0.0;
    for (const auto interval : intervals) owed += 1.0/static_cast<double>(std::max(interval, 1u));
    const double slots = std::ceil(owed-1e-9)+1.0;
    return slots >= 4294967295.0 ? 0xFFFFFFFFu : static_cast<std::uint32_t>(slots);
}
// The hard age cap (owner 2026-11-11): with lampbudget, lampqueue or lampcoverage on, no reused lamp goes longer than maxAgeMs
// without a full draw, whatever its coverage stretch or a schedule's wait. Without it a small still lamp at 60 FPS waited its
// 16-frame interval stretched to 64 and up to 32 frames more for a turn: 96 frames, 1.6 s. The frames that fit in the age at the
// lamp loop's frame time (LampFrameTime::Settled; 0, not yet settled, counts as 60 FPS), at least 1.
inline std::uint32_t LampCapFrames(float maxAgeMs, float frameMs) noexcept {
    if (!(maxAgeMs > 0.0f)) return 0xFFFFFFFFu;  // no cap
    const float frame = frameMs > 0.0f ? frameMs : 1000.0f/60.0f;
    const float fit = maxAgeMs/frame;
    return fit >= 4294967040.0f ? 0xFFFFFFFFu : std::max(1u, static_cast<std::uint32_t>(fit));
}
// Whether this frame must be a full draw: one more reuse would leave the last full draw `capFrames` frames or more behind.
inline bool LampAgeCapped(const LampHistory& lamp, std::uint32_t capFrames) noexcept {
    return capFrames && lamp.sinceRender >= capFrames-1;
}
// Whether a lamp's full draw is a refresh only: PlanLamp renders it because its interval is up, and for nothing else.
inline bool LampRefreshOnly(const LampHistory& lamp, const LampSnapshot& now, std::uint64_t tick, const LampRules& rules) noexcept {
    return lamp.cached && !lamp.moved && LampInterval(lamp, rules) > 1 && tick - lamp.lastVisit <= rules.maxIdleMs &&
           LampDue(lamp, rules) && LampSame(lamp.snapshot, now, rules.tolerance);
}
// The same for a character split copy (SplitMovingCasters): CharacterSplitReusable but for its refresh.
inline bool CharacterSplitRefreshOnly(const LampHistory& lamp, bool sameCharacters, const LampRules& rules) noexcept {
    return lamp.cached && lamp.split && sameCharacters && LampInterval(lamp, rules) > 1 && LampDue(lamp, rules);
}
// Of the sun cascades a frame drew (`rendered`, of `count`), the middle and far ones the cadence keeps: the last two, never
// the nearest.
inline std::uint32_t FarCascadesDrawn(std::uint32_t rendered, std::uint32_t count) noexcept {
    std::uint32_t kept = 0;
    for (std::uint32_t i = count >= 2 ? count-2 : 0; i < count && i < 32; ++i)
        if (i) kept |= 1u << i;
    return static_cast<std::uint32_t>(std::popcount(rendered & kept));
}
// How many refreshes a frame may take with `cascades` middle and far cascades redrawn (all of them without a limit).
inline std::uint32_t LampRefreshSlots(const LampScheduleRules& rules, std::uint32_t cascades) noexcept {
    std::uint64_t slots = 0xFFFFFFFFu;
    if (rules.queue) slots = rules.perFrame ? rules.perFrame : rules.adaptive;
    if (rules.budget) {
        const auto spent = static_cast<std::uint64_t>(cascades)*rules.cascadeCost;
        const auto left = rules.units > spent ? rules.units-spent : 0;
        slots = std::min(slots, rules.lampCost ? left/rules.lampCost : left);
    }
    return static_cast<std::uint32_t>(slots);
}
// A lamp whose refresh is due as a frame starts.
struct LampWaiting { const void* light{}; std::uint32_t waited{}, sinceRender{}, interval{1}; };
// The order turns go in: longest past due, then oldest in its own intervals, then by address (a strict weak order).
inline bool LampBefore(const LampWaiting& a, const LampWaiting& b) noexcept {
    if (a.waited != b.waited) return a.waited > b.waited;
    const auto ageA = static_cast<std::uint64_t>(a.sinceRender)*std::max(b.interval, 1u);
    const auto ageB = static_cast<std::uint64_t>(b.sinceRender)*std::max(a.interval, 1u);
    if (ageA != ageB) return ageA > ageB;
    return reinterpret_cast<std::uintptr_t>(a.light) < reinterpret_cast<std::uintptr_t>(b.light);
}
enum class LampTurn : std::uint8_t { Draw, Wait, Aged };
// One frame's turns (render thread). Begin hands the frame's refreshes to the first lamps in turn order; a lamp holding one
// draws when it comes (and the budget still pays for it), the others wait; a lamp that waited as long as it may draws anyway.
class LampSchedule {
public:
    static constexpr std::size_t maxTurns = 32;
private:
    LampScheduleRules rules_{};
    std::array<const void*, maxTurns> turns_{};
    std::uint32_t count_{}, cascades_{}, drawn_{};
    std::uint32_t Find(const void* light) const noexcept {  // count_: none
        std::uint32_t i = 0;
        while (i < count_ && turns_[i] != light) ++i;
        return i;
    }
public:
    // A frame starts: `due` are the lamps whose refresh is due (any order; reordered here), `cascades` the middle and far sun
    // cascades it redraws. Returns the turns handed out.
    std::uint32_t Begin(std::span<LampWaiting> due, std::uint32_t cascades, const LampScheduleRules& rules) {
        rules_ = rules;
        cascades_ = cascades;
        drawn_ = 0;
        count_ = 0;
        if (!On()) return 0;
        // Aged lamps draw anyway and take no turn.
        const auto waiting = std::partition(due.begin(), due.end(), [&rules](const LampWaiting& lamp) {
            return lamp.waited < LampMaxWait(lamp.interval, rules);
        });
        const auto turns = std::min<std::size_t>({LampRefreshSlots(rules, cascades), maxTurns,
                                                  static_cast<std::size_t>(waiting-due.begin())});
        std::partial_sort(due.begin(), due.begin()+static_cast<std::ptrdiff_t>(turns), waiting, LampBefore);
        for (std::size_t i = 0; i < turns; ++i) turns_[i] = due[i].light;
        count_ = static_cast<std::uint32_t>(turns);
        return count_;
    }
    bool On() const noexcept { return rules_.budget || rules_.queue; }
    // What the budget has left after the cascades and the frame's full lamp draws so far (negative when forced draws overran).
    std::int64_t Left() const noexcept {
        return static_cast<std::int64_t>(rules_.units)-static_cast<std::int64_t>(cascades_)*rules_.cascadeCost-
               static_cast<std::int64_t>(drawn_)*rules_.lampCost;
    }
    // Whether a lamp whose only reason to draw in full is its refresh, `waited` frames past due at `interval`, would draw now.
    LampTurn Peek(const void* light, std::uint32_t waited, std::uint32_t interval) const noexcept {
        if (!On()) return LampTurn::Draw;
        if (waited >= LampMaxWait(interval, rules_)) return LampTurn::Aged;
        if (Find(light) == count_ || (rules_.budget && Left() < static_cast<std::int64_t>(rules_.lampCost))) return LampTurn::Wait;
        return LampTurn::Draw;
    }
    // The same, taking the lamp's turn when it draws.
    LampTurn Turn(const void* light, std::uint32_t waited, std::uint32_t interval) noexcept {
        const auto turn = Peek(light, waited, interval);
        if (turn == LampTurn::Draw && On()) {
            const auto at = Find(light);  // the last turn takes its place
            turns_[at] = turns_[count_-1];
            --count_;
        }
        return turn;
    }
    void Drew() noexcept { ++drawn_; }  // a full lamp draw of any kind this frame
    std::uint32_t Drawn() const noexcept { return drawn_; }
    std::uint32_t Turns() const noexcept { return count_; }  // turns not yet taken
};

// Lamp screen coverage (lab experiment LampCoverage, 2026-11-11). Starfield 1.16 ranks its lamps by the screen tiles they
// cover, averaged over the last 32 frames, and gives small or far ones no shadow. A lamp's shadows fall within its reach, so
// the share of the view its reach sphere spans bounds how much of the screen they touch: here small or far lamps refresh
// less often (their interval stretched, bounded by LampRules::maxAgeFrames), with a margin so a lamp near a boundary keeps
// its size. The measure: the sphere's radius on screen as a share of half the view height, 1 when the camera is inside the
// sphere or it fills the height. What cannot be measured counts as 1 (no stretch).
using LampPoint = std::array<float, 3>;
inline float LampScreenCoverage(const LampPoint& centre, float radius, const LampPoint& eye, float tanHalfHeight) noexcept {
    const float dx = centre[0]-eye[0], dy = centre[1]-eye[1], dz = centre[2]-eye[2];
    const float distance = dx*dx+dy*dy+dz*dz;
    if (!(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(distance)) return 1.0f;
    const float tangent = distance-radius*radius;  // the squared distance to where the view's tangents touch the sphere
    if (!(tangent > 0.0f)) return 1.0f;
    const float tanHalf = tanHalfHeight > 0.05f && tanHalfHeight < 5.0f ? tanHalfHeight : 0.7f;  // else about 70 degrees
    return std::min(1.0f, radius/(std::sqrt(tangent)*tanHalf));
}
struct LampCoverageRules {
    // Size boundaries on the smoothed coverage (FPS_BENCH_LAMP_COVERAGE_LARGE and _SMALL, in thousandths).
    float largeFrom{0.2f}, smallBelow{0.08f};
    float margin{0.25f};              // a boundary is crossed upwards at (1+margin) times it, downwards below it/(1+margin)
    float smoothing{1.0f/32.0f};      // each frame's share of the average (about the last 32 frames)
    std::uint32_t mediumStretch{2}, smallStretch{4};  // FPS_BENCH_LAMP_COVERAGE_STRETCH sets the small one
};
enum class LampSize : std::uint8_t { Large, Medium, Small };
struct LampCoverageState { float average{-1.0f}; LampSize size{LampSize::Large}; };
// One frame's coverage. `restart` (first sight, or back after a long absence) takes it as the average and its size at once.
// Returns whether the size changed (a restart counts as no change).
inline bool LampCoverageSample(LampCoverageState& state, float coverage, bool restart, const LampCoverageRules& rules) noexcept {
    coverage = std::isfinite(coverage) ? std::clamp(coverage, 0.0f, 1.0f) : 1.0f;
    if (restart || !(state.average >= 0.0f)) {
        state.average = coverage;
        state.size = coverage >= rules.largeFrom ? LampSize::Large : coverage >= rules.smallBelow ? LampSize::Medium : LampSize::Small;
        return false;
    }
    const auto before = state.size;
    state.average += (coverage-state.average)*rules.smoothing;
    const float up = 1.0f+rules.margin, average = state.average;
    switch (state.size) {
    case LampSize::Large:
        if (average < rules.largeFrom/up) state.size = average < rules.smallBelow/up ? LampSize::Small : LampSize::Medium;
        break;
    case LampSize::Medium:
        if (average >= rules.largeFrom*up) state.size = LampSize::Large;
        else if (average < rules.smallBelow/up) state.size = LampSize::Small;
        break;
    case LampSize::Small:
        if (average >= rules.smallBelow*up) state.size = average >= rules.largeFrom*up ? LampSize::Large : LampSize::Medium;
        break;
    }
    return state.size != before;
}
inline std::uint32_t LampCoverageStretch(const LampCoverageState& state, const LampCoverageRules& rules) noexcept {
    return state.size == LampSize::Large ? 1u : std::max(1u, state.size == LampSize::Medium ? rules.mediumStretch : rules.smallStretch);
}
// Lamps out of view (SkipOffscreen, 2026-11-14; after Draw Calls Reducer 1.0.7's off-screen light cull, without its occlusion part).
// A shadowed lamp's maps live in the shared depth slices only until the next lamp draws over them, and are read in between by its
// own light pass, godray volume and volumetric pass (DrawWorld::DeferredLightsImpl draws a lamp's light right after its Render). The
// light pass lights only points within the lamp's reach, and every point it shades lies inside the main camera's view frustum (a
// pixel's position comes from the screen and its depth). So a lamp whose whole reach lies outside that frustum lights nothing this
// frame, and its cull, registration and draw are wasted. The test uses the four side planes of the camera's world-to-clip matrix
// (NiCamera::worldToCam, clip = M * (p, 1)): they need no depth convention, and as they all pass through the camera they also
// reject everything behind it. Only perspective matrices whose w row is a unit forward axis are accepted. Outside means wholly
// beyond one plane by more than a margin in world units (for jitter and rounding; the camera is this frame's, so a turn needs none).
struct LampViewPlanes {
    std::array<std::array<float, 4>, 4> planes{};  // normal (unit) . p + d >= 0 inside: left, right, bottom, top
    bool valid{};
};
inline LampViewPlanes LampViewOf(const float (&m)[4][4]) noexcept {
    LampViewPlanes view{};
    for (const auto& row : m)
        for (const float value : row)
            if (!std::isfinite(value)) return view;
    const double w2 = double(m[3][0])*m[3][0]+double(m[3][1])*m[3][1]+double(m[3][2])*m[3][2];
    if (!(w2 > 0.5 && w2 < 2.0)) return view;  // orthographic, degenerate or unknown
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t axis = i/2;
        const double sign = i%2 ? -1.0 : 1.0;  // w + x >= 0 (left), w - x >= 0 (right), then y
        const double a = m[3][0]+sign*m[axis][0], b = m[3][1]+sign*m[axis][1], c = m[3][2]+sign*m[axis][2], d = m[3][3]+sign*m[axis][3];
        const double length = std::sqrt(a*a+b*b+c*c);
        if (!(length > 1e-6) || !std::isfinite(length)) return {};
        view.planes[i] = {static_cast<float>(a/length), static_cast<float>(b/length), static_cast<float>(c/length), static_cast<float>(d/length)};
    }
    view.valid = true;
    return view;
}
inline double LampPlaneDistance(const std::array<float, 4>& plane, const LampPoint& p) noexcept {
    return double(plane[0])*p[0]+double(plane[1])*p[1]+double(plane[2])*p[2]+plane[3];
}
// A sphere (a lamp's reach, or its light volume's bound) wholly beyond one plane by more than `margin`. Anything not finite is in
// view.
inline bool LampSphereOutside(const LampViewPlanes& view, const LampPoint& centre, float radius, float margin) noexcept {
    if (!view.valid || !(radius > 0.0f) || !std::isfinite(radius) || !(margin >= 0.0f) || !std::isfinite(margin)) return false;
    for (const float value : centre)
        if (!std::isfinite(value)) return false;
    for (const auto& plane : view.planes)
        if (LampPlaneDistance(plane, centre) < -(double(radius)+margin)) return true;
    return false;
}
// Lamp wall occlusion policy (OcclusionCull): 0 = off, 1 = on in exteriors, 2 = auto (on in exterior cells trusted by Precombines Baker).
inline bool LampOcclusionAllowed(std::uint32_t mode, bool interior, bool bakerTrusted) noexcept {
    if (interior || mode == 0) return false;
    if (mode == 1) return true;
    return mode == 2 && bakerTrusted;
}
// Tracks Precombines Baker's monotonic scene generation counter; returns true only when an established generation advances.
inline bool LampSceneGenerationChanged(std::uint64_t& last, bool& hasLast, std::uint64_t current) noexcept {
    if (!hasLast) {
        last = current;
        hasLast = true;
        return false;
    }
    if (current == last) return false;
    last = current;
    return true;
}
// Characters near a reused lamp. A reused frame skips the lamp's cull and draw, so a character within reach that is not
// where it stood at the lamp's last cull (within `tolerance` units), or turned since (more than `turn` radians), may cast a
// different shadow now: the lamp culls and draws again. One standing as it stood then keeps the copy, whose shadow of it
// differs only by its idle motion until the lamp's next refresh. (The render watcher never sees a lamp's draws, lab
// 2026-11-01: a drawn character does not mark its lamp as moving, so this is the lamps' only check for characters.)
// Spots are where characters stand (feet, game units) and their heading (radians).
using CharacterSpot = std::array<float, 4>;
inline bool CharactersMoved(std::span<const CharacterSpot> now, std::span<const CharacterSpot> atCull,
                            float tolerance = 1.0f, float turn = 0.02f) noexcept {
    if (now.size() != atCull.size()) return true;
    if (now.empty()) return false;
    if (atCull.size() > 256) return true;
    constexpr float pi = 3.14159265f;
    const float limit2 = tolerance*tolerance;
    std::array<std::uint64_t, 4> matched{};
    for (const auto& at : now) {
        bool still = false;
        for (std::size_t j = 0; j < atCull.size(); ++j) {
            const auto word = j >> 6;
            const auto bit = std::uint64_t{1} << (j & 63);
            if (matched[word] & bit) continue;
            const auto& was = atCull[j];
            const float dx = at[0]-was[0], dy = at[1]-was[1], dz = at[2]-was[2];
            float heading = std::fmod(std::abs(at[3]-was[3]), 2.0f*pi);
            if (heading > pi) heading = 2.0f*pi - heading;
            if (dx*dx+dy*dy+dz*dz <= limit2 && heading <= turn) {
                matched[word] |= bit;
                still = true;
                break;
            }
        }
        if (!still) return true;
    }
    return false;
}

// Moved objects under a lamp's copy (lab experiment LampMovedObjects, 2026-11-14; after Draw Calls Reducer 1.0.7's baked caster motion,
// built on the character split). A followed object (a door, a physics item, a placed workshop piece) that moves under a held copy made
// the lamp draw in full every frame it moved, and kept it from copying again for a while (copyRetryAt). Instead it joins the split's
// roots: the next build leaves it out of the copy and every reuse draws it on top (CharacterCull, PutCopyBack and keepDepth, as for
// characters). Once it has not moved for settleMs it leaves the roots, and every lamp whose split copy was built without it builds
// again with it in place. One record per object, shared by the lamps; `bound` and `turn` as the copies follow them (CopiedMoved).
struct LampMovedObject {
    std::uint32_t id{};               // the reference's handle
    std::array<float, 4> bound{};     // its 3D root's world bound when last seen
    std::array<float, 9> turn{};      // and its world rotation
    std::uint64_t changedAt{};        // when it last moved (ms)
};
// Whether a followed object's place differs from what was recorded: its bound by more than half a unit, or its rotation by more
// than `turnTolerance` in any element (a NaN counts as moved).
inline bool LampObjectMoved(const std::array<float, 4>& was, const std::array<float, 9>& wasTurn, const std::array<float, 4>& bound,
                            const std::array<float, 9>& turn, float turnTolerance) noexcept {
    for (std::size_t i = 0; i < bound.size(); ++i)
        if (!(std::abs(bound[i]-was[i]) <= 0.5f)) return true;
    return LampTurned(wasTurn, turn, turnTolerance);
}
// One look at a moved object this frame: a new place restarts its quiet time. Returns whether it has settled (no move for settleMs).
inline bool LampObjectSettled(LampMovedObject& object, const std::array<float, 4>& bound, const std::array<float, 9>& turn,
                              std::uint64_t now, std::uint64_t settleMs, float turnTolerance) noexcept {
    if (LampObjectMoved(object.bound, object.turn, bound, turn, turnTolerance)) {
        object.bound = bound;
        object.turn = turn;
        object.changedAt = now;
    }
    return now-object.changedAt >= settleMs;
}
// A character's 3D, hashed (lab experiment LampActor3D): FNV-1a over the nodes under its root, depth first, at most maxNodes. An
// equipment or model swap replaces nodes (new pointers), so the hash changes while the character stands still; a pose does not.
// `children(node)` gives a node's children (nulls allowed).
template <class Node, class Children>
inline std::uint64_t LampTreeHash(const Node* root, Children&& children, std::size_t maxNodes = 512) {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    std::vector<const Node*> stack;
    if (root) stack.push_back(root);
    std::size_t seen = 0;
    while (!stack.empty() && seen < maxNodes) {
        const Node* node = stack.back();
        stack.pop_back();
        ++seen;
        auto value = reinterpret_cast<std::uintptr_t>(node);
        for (int byte = 0; byte < 8; ++byte, value >>= 8) hash = (hash ^ (value & 0xFF))*0x100000001B3ull;
        for (const Node* child : children(node))
            if (child) stack.push_back(child);
    }
    return (hash ^ seen)*0x100000001B3ull;
}

// Automatic mode (AutoReuse): reuse engages where shadowed lamps are in view and lets go, freeing the copies, after a
// long stretch with fewer. Fed once per window with the distinct shadowed lamps seen in it. Until 1.0.7 it engaged at 6
// lamps (lamp shadow mods only); from 1.0.8 at 2: Diamond City's two shadowed lamps cost 0.78 ms of a 9.8 ms frame
// every frame without it (lab 2026-11-07).
struct LampAutoRules {
    std::uint32_t on{2};             // lamps in view from which reuse engages
    std::uint32_t off{1};            // fewer than this counts as light
    std::uint32_t onWindows{2};      // consecutive heavy windows before engaging
    std::uint32_t offWindows{120};   // consecutive light windows before letting go (30 s at 250 ms)
};
class LampAuto {
    bool engaged_{};
    std::uint32_t heavy_{}, light_{};
public:
    // Returns whether the state changed.
    bool Window(std::uint32_t lamps, const LampAutoRules& r) noexcept {
        heavy_ = lamps >= r.on ? heavy_+1 : 0;
        light_ = lamps < r.off ? light_+1 : 0;
        if (!engaged_ && heavy_ >= r.onWindows) { engaged_ = true; light_ = 0; return true; }
        if (engaged_ && light_ >= r.offWindows) { engaged_ = false; heavy_ = 0; return true; }
        return false;
    }
    bool Engaged() const noexcept { return engaged_; }
    void Reset() noexcept { *this = {}; }
};

// LazyCullList: whether a frame's adds to the lamps' culling list are kept aside. Keeping them aside saves the fill on a
// frame where nobody reads the list, and costs a little on a frame where somebody does (the adds are then made after all,
// from the kept copies). So it follows the share of recent frames with a reader and keeps adds aside only while that is
// low, with a margin so it does not flip from frame to frame. It starts as the game does: nothing is kept aside until
// frames without a reader have been seen.
class LampListPolicy {
    float share_{1.0f};
    bool lazy_{};
public:
    // The frame that just ended had a reader or not; returns whether the next frame's adds are kept aside.
    bool Frame(bool read) noexcept {
        share_ += ((read ? 1.0f : 0.0f)-share_)*0.125f;
        lazy_ = share_ < (lazy_ ? 0.6f : 0.4f);
        return lazy_;
    }
    float Share() const noexcept { return share_; }
};

// The copies' video memory: which copies to release, least recently seen first, so `needed` more bytes fit in
// `budget`. Copies seen within `recentMs` of `now` stay: their lamps are still in view, and with more lamps in view
// than the budget holds, releasing them would only have every lamp release another's copy and copy again. Empty when
// it cannot fit even after releasing everything it may (the lamp then draws as usual).
struct LampCopy { const void* light{}; std::uint64_t bytes{}, lastVisit{}; bool cached{true}; };
inline std::vector<const void*> LampEvictions(std::span<const LampCopy> copies, const void* keep, std::uint64_t needed,
                                              std::uint64_t budget, std::uint64_t now, std::uint64_t recentMs, bool& fits) {
    std::uint64_t used = 0;
    for (const auto& copy : copies) used += copy.bytes;
    std::vector<const void*> out;
    fits = needed <= budget;
    if (!fits || used+needed <= budget) return out;
    std::vector<LampCopy> order(copies.begin(), copies.end());
    std::sort(order.begin(), order.end(), [](const LampCopy& a, const LampCopy& b) {
        if (a.cached != b.cached) return !a.cached;
        return a.lastVisit < b.lastVisit;
    });
    for (const auto& copy : order) {
        if (used+needed <= budget) break;
        if (copy.light == keep || (copy.cached && copy.lastVisit+recentMs >= now)) continue;
        used -= copy.bytes;
        out.push_back(copy.light);
    }
    fits = used+needed <= budget;
    if (!fits) out.clear();
    return out;
}
// Lab GpuBoundLamps (2026-11-18): whether the graphics card limits the frame, from how long Present waits (Main::Swap's call; a GPU
// behind the CPU makes it wait for a free back buffer) against the main loop's frame time, both smoothed over about 16 frames. It
// engages once the wait reaches `engage` of the frame and lets go below `release`, so a scene near the line does not flip each frame.
struct GpuBoundDetector {
    double waitMs{}, frameMs{};
    bool bound{};
    void Sample(double presentMs, double loopMs, double engage = 0.25, double release = 0.15) noexcept {
        if (!(loopMs > 0.0) || loopMs > 250.0 || !(presentMs >= 0.0) || presentMs > loopMs) return;  // a load or a hitch: no sample
        waitMs = frameMs > 0.0 ? waitMs+(presentMs-waitMs)/16.0 : presentMs;
        frameMs = frameMs > 0.0 ? frameMs+(loopMs-frameMs)/16.0 : loopMs;
        const double share = waitMs/frameMs;
        bound = bound ? share >= release : share >= engage;
    }
};
// The copies' budget (2026-11-18; a player: 1.0.9 slowed down the longer they played). `megabytes` is CacheMegabytes: a value
// the player set wins. 0 (the default) is automatic: the 256 MB of 1.0.x held 8 to 16 lamps of 2048-texel shadow maps, so it
// grows with the maps' area (4096: 1024 MB; 1024: 64 MB; `mapWidth` 0: not known yet, 2048), and then takes at most half of
// what the system still grants the game in video memory (DXGI's budget minus its current usage, measured with no copies held),
// so the copies never push the game past its budget, where the driver starts moving its textures out. vramBudget 0: not known
// (the scaled size alone).
inline constexpr std::uint64_t lampCopyBaseBytes = std::uint64_t{256} << 20;
inline std::uint64_t LampCopyBudget(std::uint32_t megabytes, std::uint32_t mapWidth, std::uint64_t vramBudget,
                                    std::uint64_t vramUsage) noexcept {
    if (megabytes) return std::uint64_t{megabytes} << 20;
    const std::uint64_t width = mapWidth ? mapWidth : 2048;
    std::uint64_t bytes = lampCopyBaseBytes * width * width / (std::uint64_t{2048} * 2048);
    if (vramBudget) bytes = std::min(bytes, vramBudget > vramUsage ? (vramBudget - vramUsage) / 2 : 0);
    return bytes;
}
// Travel frees every copy (2026-11-18): the player's cell changed and the old or the new one is an interior (a door, a load
// screen), or the player jumped further than two exterior cells since the last look (fast travel, coc), whether or not the
// cell has changed yet (a coc moved the player a look before its cell changed, soak fs126-lamp-vram-02). Walking from one
// exterior cell into the next frees nothing: the lamps left behind lose their copies to the stale sweep after a while.
inline constexpr float lampTravelUnits = 8192.0f;
inline bool LampTravel(bool cellChanged, bool wasInterior, bool isInterior, float jumpSquared) noexcept {
    return (cellChanged && (wasInterior || isInterior)) || !(jumpSquared <= lampTravelUnits * lampTravelUnits);
}

// Lab LampVerify. At Fort Hagen under a lamp mod nearly
// every full lamp draw that reuse left was a refresh of a copy that still stood (lampSchedRefresh at least 99% of lampSchedRedraws):
// a refresh exists to notice what nothing follows (an object placed or spawned in the lamp's reach, a static removed) and paid a
// whole cull, registration and draw for it. A verified refresh culls the lamp as the engine does, but each registration into its maps
// is only summed into a set and dropped; when that set equals the set of the full cull its copy was drawn from and nothing in it
// moves, the copy stands for another interval. Every `every`-th refresh, and any refresh `maxMs` or more after the last full draw,
// still draws in full (a mesh's level of detail, a texture or a fade the set cannot see). Anything the caller is unsure of draws in
// full too.
// A set: two sums of differently mixed registration keys and their count, so it does not depend on the order (registrations may
// come from several threads) and it counts a registration made twice.
struct LampVerifySet {
    std::uint64_t first{}, second{};
    std::uint32_t count{};
    friend bool operator==(const LampVerifySet&, const LampVerifySet&) noexcept = default;
};
inline std::uint64_t LampVerifyMixFirst(std::uint64_t x) noexcept {  // SplitMix64's finalizer
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
inline std::uint64_t LampVerifyMixSecond(std::uint64_t x) noexcept {  // xxHash64's avalanche
    x ^= x >> 33;
    x *= 0xC2B2AE3D27D4EB4Full;
    x ^= x >> 29;
    x *= 0x165667B19E3779F9ull;
    return x ^ (x >> 32);
}
inline std::uint64_t LampVerifyFold(std::uint64_t hash, std::uint64_t value) noexcept {
    return LampVerifyMixFirst(hash ^ (value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2)));
}
// One registration's key: the geometry and its shader property, the registration's sub-index and the map it went into, and where the
// geometry stands, from its NiTransform's 16 floats (the rotation rows' fourth lanes skipped): rotation in hundredths, translation on
// a 2-unit grid, scale in thousandths. A caster that moved and came to rest elsewhere changes its key; one that sits on a grid line
// may change it with float noise, which only costs a full draw. False for a value that is not finite or absurdly large.
inline bool LampVerifyKey(std::uintptr_t geometry, std::uintptr_t property, std::uint32_t sub, std::uint32_t map,
                          const std::array<float, 16>& world, std::uint64_t& key) noexcept {
    std::uint64_t hash = LampVerifyFold(LampVerifyFold(geometry, property), (static_cast<std::uint64_t>(sub) << 8) | (map & 0xFFu));
    for (std::size_t i = 0; i < world.size(); ++i) {
        if (i < 12 && i % 4 == 3) continue;
        const float value = world[i];
        if (!std::isfinite(value) || std::abs(value) > 1.0e9f) return false;
        const double grain = i < 12 ? 0.01 : i < 15 ? 2.0 : 0.001;
        hash = LampVerifyFold(hash, static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(static_cast<double>(value) / grain))));
    }
    key = hash;
    return true;
}
inline void LampVerifyAdd(LampVerifySet& set, std::uint64_t key) noexcept {
    set.first += LampVerifyMixFirst(key);
    set.second += LampVerifyMixSecond(key);
    ++set.count;
}
struct LampVerifyRules {
    std::uint32_t every{4};      // of a lamp's refreshes, every this many draws in full (FPS_BENCH_LAMP_VERIFY_EVERY; 1: none verified)
    std::uint64_t maxMs{2000};   // no lamp goes longer than this without a full draw (FPS_BENCH_LAMP_VERIFY_MAX_MS)
};
// One lamp's verify state (render thread): the set of the full cull its copy was drawn from.
struct LampVerifyState {
    LampVerifySet set{};
    std::uint64_t copiedAt{};  // that copy's time (the cache's copiedAt): the set stands for that copy only
    std::uint64_t drawnAt{};   // when that full draw was (ms)
    std::uint32_t verified{};  // refreshes verified since
    bool recorded{};
};
enum class LampVerifyChoice : std::uint8_t { Verify, NoRecord, Every, Age };
// A due refresh of a lamp whose copy was taken at `copiedAt`: verified, or drawn in full and why.
inline LampVerifyChoice LampVerifyChoose(const LampVerifyState& state, std::uint64_t copiedAt, std::uint64_t now,
                                         const LampVerifyRules& rules) noexcept {
    if (!state.recorded || state.copiedAt != copiedAt) return LampVerifyChoice::NoRecord;
    if (rules.every <= 1 || state.verified + 1 >= rules.every) return LampVerifyChoice::Every;
    if (now < state.drawnAt || now - state.drawnAt >= rules.maxMs) return LampVerifyChoice::Age;
    return LampVerifyChoice::Verify;
}
enum class LampVerifyOutcome : std::uint8_t { Clean, Dirty, Moving, Unsure };
// A verify cull's outcome against its copy's set: the caller's doubts first, then a moving caster, then the two sets.
inline LampVerifyOutcome LampVerifyJudge(const LampVerifySet& copy, const LampVerifySet& now, bool moving, bool unsure) noexcept {
    if (unsure) return LampVerifyOutcome::Unsure;
    if (moving) return LampVerifyOutcome::Moving;
    return copy == now ? LampVerifyOutcome::Clean : LampVerifyOutcome::Dirty;
}
// After a full draw whose cull recorded `set` (`valid`: nothing unsure in it): a copy taken from it (`kept`, at `copiedAt`) keeps the
// set and starts counting refreshes again; a draw that kept no copy, or an unsure set, leaves nothing to verify against.
inline void LampVerifyRecord(LampVerifyState& state, bool kept, bool valid, const LampVerifySet& set, std::uint64_t copiedAt,
                             std::uint64_t now) noexcept {
    state = kept && valid ? LampVerifyState{set, copiedAt, now, 0, true} : LampVerifyState{};
}
// A verified refresh: the lamp's history as after a refresh that kept its copy (LampRendered with a copy kept), but its snapshot stays
// the copy's (nothing was drawn, so the cameras the reuse puts back are still the copy's). Counts the verified refresh.
inline void LampVerified(LampHistory& lamp, LampVerifyState& state, const LampRules& rules) noexcept {
    const bool due = lamp.waited == 0 && LampDue(lamp, rules);
    lamp.waited = 0;
    lamp.moved = false;
    lamp.sinceRender = 0;
    const auto interval = LampInterval(lamp, rules);
    lamp.progress = due && interval > 1 ? lamp.progress + LampStep(lamp, rules) - lampTurn : 0;
    ++state.verified;
}
// The self-check's turns: every `every`-th clean verify (counted from 1) draws in full anyway, and its cull's set is compared.
inline bool LampVerifyCheckTurn(std::uint64_t cleanSeen, std::uint32_t every) noexcept {
    return every && cleanSeen && cleanSeen % every == 0;
}
}  // namespace fps
