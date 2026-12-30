// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "CascadeCadence.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

using namespace fss;

namespace {
int failures = 0;
void Check(bool ok, const char* what, int line) {
    if (!ok) {
        std::printf("FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) Check((x), #x, __LINE__)

CascadeView View(std::uint32_t count) {
    CascadeView v{};
    v.count = count;
    v.rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    v.frustum = {-1, 1, 1, -1, 5, 10000};
    v.light = 0x1000;
    for (std::uint32_t i = 0; i < count; ++i) {
        v.cameras[i] = 0x2000 + i;
        v.accumulators[i] = 0x3000 + i;
        v.sun[i] = {0.3f, 0.2f, -0.9f};
        v.slots[i] = 2ull << 32 | i;
        v.splitEnds[i] = 1000.0f * (i + 1);
    }
    v.shadowDistance = 1000.0f * (count + 1);
    v.cell = 0x4000;
    return v;
}
// Runs `frames` frames of a still view; returns how often each cascade drew.
std::array<int, 4> Run(CascadeCadence& c, const CadenceSettings& s, CascadeView v, int frames) {
    std::array<int, 4> drawn{};
    for (int f = 0; f < frames; ++f) {
        const auto kept = c.Plan(s, v);
        const auto all = (1u << v.count) - 1;
        const auto rendered = all & ~kept;
        for (std::uint32_t i = 0; i < v.count; ++i)
            if (rendered >> i & 1) ++drawn[i];
        c.Rendered(rendered, v);
    }
    return drawn;
}
}  // namespace

int main() {
    {  // two splits (Skyrim's default): the far cascade draws every fourth frame while still, the near one always
        CascadeCadence c;
        CadenceSettings s{};
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        const auto drawn = Run(c, s, View(2), 41);
        CHECK(drawn[0] == 41);
        CHECK(drawn[1] >= 10 && drawn[1] <= 12);
    }
    {  // three splits: middle every second, far every fourth, never both kept beyond maxWaiting
        CascadeCadence c;
        CadenceSettings s{};
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        auto v = View(3);
        int bothKept = 0;
        for (int f = 0; f < 64; ++f) {
            const auto kept = c.Plan(s, v);
            if ((kept & 6) == 6) ++bothKept;
            CHECK(!(kept & 1));
            c.Rendered(7u & ~kept, v);
        }
        CHECK(bothKept > 0);
    }
    {  // a move beyond the limit redraws at once
        CascadeCadence c;
        CadenceSettings s{};
        auto v = View(2);
        c.Plan(s, v);
        c.Rendered(3, v);
        CHECK(c.Plan(s, v) == 2);
        c.Rendered(1, v);
        v.eye.x += 65;
        CHECK(c.Plan(s, v) == 0);
    }
    {  // a turn beyond 2 degrees redraws
        CascadeCadence c;
        CadenceSettings s{};
        auto v = View(2);
        c.Plan(s, v);
        c.Rendered(3, v);
        const float a = 3.0f * 0.0174533f;
        v.rotation = {std::cos(a), -std::sin(a), 0, std::sin(a), std::cos(a), 0, 0, 0, 1};
        CHECK(c.Plan(s, v) == 0);
    }
    {  // the sun: 0.05 degrees tolerated, more not, exact when asked
        CascadeCadence c;
        CadenceSettings s{};
        auto v = View(2);
        c.Plan(s, v);
        c.Rendered(3, v);
        auto w = v;
        const float a = 0.03f * 0.0174533f;
        const auto d = v.sun[1];
        w.sun[1] = {d.x * std::cos(a) - d.y * std::sin(a), d.x * std::sin(a) + d.y * std::cos(a), d.z};
        CHECK(c.Plan(s, w) == 2);
        c.Rendered(1, w);
        const float b = 0.2f * 0.0174533f;
        w.sun[1] = {d.x * std::cos(b) - d.y * std::sin(b), d.x * std::sin(b) + d.y * std::cos(b), d.z};
        CHECK(c.Plan(s, w) == 0);
        // Small non-zero angle (0.01 deg): double-precision cosine must not round to 1.0 and fall back to Exact().
        CascadeCadence fine;
        CadenceSettings fs{};
        fs.minSunCosine = std::cos(0.01 * 0.017453292519943295);
        fine.Plan(fs, v);
        fine.Rendered(3, v);
        auto fw = v;
        const float small = 0.005f * 0.0174532925f;
        fw.sun[1] = {d.x * std::cos(small) - d.y * std::sin(small), d.x * std::sin(small) + d.y * std::cos(small), d.z};
        CHECK(fine.Plan(fs, fw) == 2);
        CascadeCadence exact;
        CadenceSettings e{};
        e.minSunCosine = 1.0;
        exact.Plan(e, v);
        exact.Rendered(3, v);
        auto x = v;
        x.sun[1].x += 1e-6f;
        CHECK(exact.Plan(e, x) == 0);
    }
    {  // another camera, accumulator, light, cell, slice or projection redraws
        CascadeCadence c;
        CadenceSettings s{};
        auto v = View(2);
        c.Plan(s, v);
        c.Rendered(3, v);
        auto w = v;
        w.cameras[1] = 0x9999;
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.slots[1] = 0xFFFFFFFFull << 32 | 1;
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.cell = 0x5000;
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.frustum[5] = 20000;
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.frustum[4] = 2;  // only the near plane moved (Improved Camera): the far cascade may wait
        CHECK(c.Plan(s, w) == 2);
        c.Rendered(3, v);
        w = v;
        w.splitEnds[1] *= 1.5f;
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.shadowDistance = 1.5f * v.shadowDistance;  // the last cascade's end moved out
        CHECK(c.Plan(s, w) == 0);
        c.Rendered(3, v);
        w = v;
        w.shadowDistance = 0.5f * v.shadowDistance;  // moved in: harmless
        CHECK(c.Plan(s, w) != 0);
    }
    {  // age limits: at 144 fps the far cascade waits up to 50 ms
        CascadeCadence c;
        CadenceSettings s{};
        auto v = View(2);
        v.frameMs = 1000.0f / 144.0f;
        const auto drawn = Run(c, s, v, 73);
        CHECK(drawn[1] >= 9 && drawn[1] <= 11);  // about every 7th frame
    }
    {  // CrunchyBiscuit007 with two splits: the two cascades take turns
        CascadeCadence c;
        CadenceSettings s = CrunchyBiscuit007(CadenceSettings{});
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        auto v = View(2);
        c.Plan(s, v);
        c.Rendered(3, v);
        for (int f = 0; f < 20; ++f) {
            const auto kept = c.Plan(s, v);
            CHECK(kept == 1 || kept == 2);
            c.Rendered(3u & ~kept, v);
        }
    }
    {  // empty cascades (including 4 splits, both with known and unknown 4th split end)
        std::array<float, maxCascades> ends{1000, 3000, 3000, 0};
        CHECK(EmptyCascades(ends, 3) == 4);
        CHECK(EmptyCascades(ends, 4) == 4);  // unknown 4th end must not discard empty cascade 2
        ends = {1000, 3000, 3000, 3000};
        CHECK(EmptyCascades(ends, 4) == (4 | 8));
        ends = {1000, 3000, 5000, 5000};
        CHECK(EmptyCascades(ends, 4) == 8);
        ends = {1000, 3000, 8000, 0};
        CHECK(EmptyCascades(ends, 3) == 0);
        CHECK(EmptyCascades(ends, 4) == 0);
        ends = {0, 0, 0, 0};
        CHECK(EmptyCascades(ends, 3) == 0);
    }
    {  // a changed cascade count starts over
        CascadeCadence c;
        CadenceSettings s{};
        c.Plan(s, View(2));
        c.Rendered(3, View(2));
        CHECK(c.Plan(s, View(3)) == 0);
        CHECK(!c.Valid(0));
    }
    {  // the near age cap: at 125 FPS the near cascade draws every other frame and never waits two frames running; the
       // outer cascades keep their waits (one frame more where their turn meets the near one's, so they draw apart)
        CascadeCadence c;
        CadenceSettings s{};
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        s.nearMaxAgeMs = 17;
        auto v = View(3);
        v.frameMs = 8;
        std::array<int, 3> drawn{}, waited{}, longest{};
        for (int f = 0; f < 81; ++f) {
            const auto kept = c.Plan(s, v);
            for (std::uint32_t i = 0; i < 3; ++i) {
                if (kept >> i & 1) {
                    longest[i] = std::max(longest[i], ++waited[i]);
                } else {
                    ++drawn[i];
                    waited[i] = 0;
                }
            }
            c.Rendered(7u & ~kept, v);
        }
        CHECK(longest[0] == 1);
        CHECK(drawn[0] >= 40 && drawn[0] <= 42);
        CHECK(longest[1] >= 1 && longest[1] <= 2);
        CHECK(longest[2] >= 3 && longest[2] <= 4);
        CHECK(drawn[2] <= 21);
    }
    {  // below that frame rate it changes nothing
        CascadeCadence c;
        CadenceSettings s{};
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        s.nearMaxAgeMs = 17;
        auto v = View(2);
        v.frameMs = 10;
        const auto drawn = Run(c, s, v, 41);
        CHECK(drawn[0] == 41);
        CHECK(drawn[1] >= 10 && drawn[1] <= 12);
    }
    {  // a move beyond the limit redraws a waiting near cascade at once
        CascadeCadence c;
        CadenceSettings s{};
        s.nearMaxAgeMs = 17;
        auto v = View(2);
        v.frameMs = 8;
        c.Plan(s, v);
        c.Rendered(3, v);
        v.eye = {100, 0, 0};
        CHECK(!(c.Plan(s, v) & 1));
    }
    {  // the inner age cap with four splits: the second cascade waits every other frame at 100 FPS, never two running, and
       // does not take the middle and far cascades' waiting places; at 60 FPS it draws every frame
        CascadeCadence c;
        CadenceSettings s{};
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        s.innerMaxAgeMs = 25;
        auto v = View(4);
        v.frameMs = 10;
        std::array<int, 4> drawn{}, waited{}, longest{};
        for (int f = 0; f < 81; ++f) {
            const auto kept = c.Plan(s, v);
            for (std::uint32_t i = 0; i < 4; ++i) {
                if (kept >> i & 1) {
                    longest[i] = std::max(longest[i], ++waited[i]);
                } else {
                    ++drawn[i];
                    waited[i] = 0;
                }
            }
            c.Rendered(15u & ~kept, v);
        }
        CHECK(drawn[0] == 81);
        CHECK(longest[1] == 1 && drawn[1] >= 40 && drawn[1] <= 42);
        CHECK(longest[2] >= 1 && longest[2] <= 2);
        CHECK(longest[3] >= 3 && longest[3] <= 4);
        CascadeCadence slow;
        auto w = View(4);
        w.frameMs = 16.7f;
        const auto every = Run(slow, s, w, 41);
        CHECK(every[1] == 41);
    }
    {  // receding-actor detection and refusal: moving away from the sun redraws only that cascade; toward/sideways/still keeps
        const Vec3 sun{1.0f, 0.0f, -1.0f};  // shining toward +x, -z
        CHECK(ActorReceded({0, 0, 0}, {3, 0, 0}, sun, 1.0f));    // walked away from the sun (+2.12 along sun)
        CHECK(!ActorReceded({0, 0, 0}, {0.5f, 0, 0}, sun, 1.0f));  // below bias threshold
        CHECK(!ActorReceded({0, 0, 0}, {-5, 0, 0}, sun, 1.0f));  // walked toward the sun
        CHECK(!ActorReceded({0, 0, 0}, {0, 10, 0}, sun, 1.0f));  // walked perpendicular to the sun
        CHECK(!ActorReceded({0, 0, 0}, {0, 0, 0}, sun, 1.0f));   // standing still

        CascadeCadence c;
        CadenceSettings s = SmoothPacing(CadenceSettings{});  // maxWaiting = 1
        s.midMaxAgeMs = s.farMaxAgeMs = 0;
        auto v = View(3);
        c.Plan(s, v);
        c.Rendered(7, v);
        auto w = v;
        w.actorRecededMask = 1u << 1;  // cascade 1 has a receding NPC: cascade 1 must draw, cascade 2 can still wait
        const auto kept = c.Plan(s, w);
        CHECK(!(kept & (1u << 1)));
        CHECK((kept & (1u << 2)) != 0);
        const auto refused = c.TakeRefusals();
        CHECK(refused[static_cast<std::size_t>(CadenceRefusal::Actor)] == 1);
    }
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("all passed\n");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
