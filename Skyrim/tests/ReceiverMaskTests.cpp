// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "ReceiverMask.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace fss::receivers;

namespace {
int failures = 0;
void Check(bool ok, const char* what, int line) {
    if (!ok) {
        std::printf("FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) Check((x), #x, __LINE__)

constexpr double nearPlane = 10, farPlane = 10000, eyeHeight = 1000;
constexpr std::uint32_t screen = 640;  // square and 90 degrees across: the camera sees the ground from -1000 to 1000
constexpr double a = farPlane / (farPlane - nearPlane), b = -nearPlane * farPlane / (farPlane - nearPlane);

// A camera 1000 units above the ground (z = 0) looking straight down; its matrix is relative to the eye, as Skyrim's is.
Matrix CameraViewProj() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -a, -1, 0, 0, b, 0}; }
// The same camera with the eye in the matrix.
Matrix AbsoluteViewProj() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -a, -1, 0, 0, eyeHeight * a + b, eyeHeight}; }

Grid Ground() {
    Grid g;
    g.frame = 7;
    g.width = g.height = screen;
    g.tileSize = TileSize(screen, screen);
    g.columns = g.rows = (screen + g.tileSize - 1) / g.tileSize;
    g.viewProj = CameraViewProj();
    Invert(g.viewProj, g.inverse);
    g.origin = {0, 0, eyeHeight};
    g.minDepth.assign(static_cast<std::size_t>(g.columns) * g.rows, static_cast<float>(a + b / eyeHeight));
    g.maxDepth = g.minDepth;
    return g;
}
// The sun overhead; the cascade spans -2000 to 2000 in x and y, mapped to -1 to 1.
LightView Overhead() {
    LightView v;
    v.worldToLight = {1.0 / 2000, 0, 0, 0, 0, 1.0 / 2000, 0, 0, 0, 0, -1.0 / 2000, 0, 0, 0, 0, 1};
    v.direction = {0, 0, -1};
    v.minX = v.minY = -1;
    v.maxX = v.maxY = 1;
    return v;
}
// The sun 45 degrees up, shining towards +x: a caster h units up drops its shadow h units further along x.
LightView Slanted() {
    const double k = 1.0 / (std::sqrt(2.0) * 2000);
    LightView v = Overhead();
    v.worldToLight = {k, 0, k, 0, 0, 1.0 / 2000, 0, 0, k, 0, -k, 0, 0, 0, 0, 1};
    v.direction = {1, 0, -1};
    return v;
}

const double above[3] = {0, 0, 100}, touching[3] = {0, 0, 10}, below[3] = {0, 0, -500};
const double offScreen[3] = {1800, 0, 100}, pastEdge[3] = {1100, 0, 100};
const double outside[3] = {5000, 0, 100}, straddling[3] = {2020, 0, 0};
}  // namespace

int main() {
    {  // tiles of about 30 pixels at 1080p (a 64 x 36 grid), wide screens capped in columns
        CHECK(TileSize(1920, 1080) == 30);
        CHECK(TileSize(2560, 1440) == 40);
        CHECK(TileSize(3840, 2160) == 60);
        CHECK(TileSize(16384, 1080) == 64);
        CHECK(TileSize(64, 64) == 8);
    }
    {  // the inverse undoes the camera; a singular matrix has none
        const auto m = CameraViewProj();
        Matrix inv{};
        CHECK(Invert(m, inv));
        double worst = 0;
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                double sum = 0;
                for (int k = 0; k < 4; ++k) sum += m[r * 4 + k] * inv[k * 4 + c];
                worst = std::max(worst, std::abs(sum - (r == c ? 1.0 : 0.0)));
            }
        }
        CHECK(worst < 1e-9);
        CHECK(!Invert(Matrix{}, inv));
    }
    {  // no readback yet: every caster is kept
        Mask m;
        m.Build(Grid{}, Overhead());
        CHECK(!m.Ready());
        CHECK(m.Coverage() == 0);
        CHECK(!m.Rejects(below, 50));
        CHECK(!m.Rejects(offScreen, 50));
        Mask unbuilt;
        CHECK(!unbuilt.Rejects(below, 50));
        CHECK(!unbuilt.Misses(outside, 50));
    }
    {  // flat ground under an overhead sun
        Mask m;
        m.Build(Ground(), Overhead());
        CHECK(m.Ready());
        CHECK(m.Coverage() >= 17 * 17 && m.Coverage() <= 18 * 18);
        CHECK(!m.Rejects(above, 50));      // its shadow falls on the ground in view
        CHECK(!m.Rejects(touching, 50));   // it reaches into the ground
        CHECK(m.Rejects(below, 50));       // under the ground: past every receiver along the light
        CHECK(m.Rejects(offScreen, 50));   // its shadow lands on ground out of view
        CHECK(!m.Rejects(pastEdge, 50));   // just past the edge of the view: kept by the one-cell margin
        CHECK(!m.Rejects(above, -1));      // a broken bound is kept
        const double nan[3] = {std::numeric_limits<double>::quiet_NaN(), 0, 0};
        CHECK(!m.Rejects(nan, 50));
    }
    {  // the cascade's extent
        Mask m;
        m.Build(Ground(), Overhead());
        CHECK(m.Misses(outside, 50));
        CHECK(!m.Rejects(outside, 50));  // wholly outside the mask: kept
        CHECK(!m.Misses(above, 50));
        CHECK(!m.Misses(straddling, 50));
    }
    {  // sky tiles receive nothing
        auto g = Ground();
        for (std::uint32_t r = 0; r < g.rows; ++r) {
            for (std::uint32_t c = 0; c < g.columns / 2; ++c) {
                g.minDepth[static_cast<std::size_t>(r) * g.columns + c] = 1.0f;
                g.maxDepth[static_cast<std::size_t>(r) * g.columns + c] = 1.0f;
            }
        }
        Mask m;
        m.Build(g, Overhead());
        CHECK(m.Ready());
        const double overSky[3] = {-600, 0, 100}, overGround[3] = {600, 0, 100};
        CHECK(m.Rejects(overSky, 50));
        CHECK(!m.Rejects(overGround, 50));
        auto sky = Ground();
        sky.minDepth.assign(sky.minDepth.size(), 1.0f);
        sky.maxDepth = sky.minDepth;
        Mask s;
        s.Build(sky, Overhead());
        CHECK(s.Ready());
        CHECK(s.Coverage() == 0);
        CHECK(s.Rejects(above, 50));
    }
    {  // the air seen counts as receivers when asked for, between the given view depths
        auto sky = Ground();
        sky.minDepth.assign(sky.minDepth.size(), 1.0f);
        sky.maxDepth = sky.minDepth;
        const double high[3] = {0, 0, 100}, side[3] = {1500, 0, 900}, deep[3] = {0, 0, -2500};
        Mask all, near, far;
        all.Build(sky, Overhead(), 0, 1e7);
        near.Build(sky, Overhead(), 0, 1000);
        far.Build(sky, Overhead(), 0, 3000);
        CHECK(all.Ready() && near.Ready() && far.Ready());
        CHECK(!all.Rejects(high, 10));
        CHECK(!near.Rejects(high, 10));
        CHECK(near.Rejects(side, 10));
        CHECK(!far.Rejects(side, 10));
        CHECK(far.Rejects(deep, 10));
        CHECK(!all.Rejects(deep, 10));
        Mask beyond;
        beyond.Build(sky, Overhead(), 2000, 3000);
        CHECK(!beyond.Rejects(high, 10));
        CHECK(beyond.Rejects(deep, 10));
    }
    {  // receivers outside the map's depths do not count
        auto v = Overhead();
        v.depthMax = -50;  // the ground (light depth 0) lies past the map's far end
        Mask m, full;
        m.Build(Ground(), v);
        full.Build(Ground(), Overhead());
        CHECK(m.Ready() && m.Coverage() == 0);
        CHECK(m.Rejects(above, 10));
        CHECK(!full.Rejects(above, 10));
        v.depthMax = 50;  // the ground inside: counts, capped at the far end
        m.Build(Ground(), v);
        CHECK(!m.Rejects(above, 10));
        const double deepCaster[3] = {0, 0, -100};
        CHECK(m.Rejects(deepCaster, 10));
    }
    {  // a piece reaching past the map's depths counts only where it lies inside them
        auto g = Ground();
        g.minDepth.assign(g.minDepth.size(), static_cast<float>(a + b / 100.0));  // from 100 units below the eye to the ground
        auto v = Overhead();
        v.depthMin = -700;  // heights 600 to 700
        v.depthMax = -600;
        Mask m;
        m.Build(g, v);
        const double middle[3] = {0, 0, 650}, wide[3] = {800, 0, 650};
        CHECK(m.Ready());
        CHECK(!m.Rejects(middle, 10));
        CHECK(m.Rejects(wide, 10));  // the view at heights 600 to 700 reaches only 400 to the side
        Mask open;
        open.Build(g, Overhead());
        CHECK(!open.Rejects(wide, 10));
    }
    {  // the cell pass's rows place a point (relative to the grid's origin) in the cell and at the depth the mask's mapping does
        auto v = Slanted();
        v.depthMin = -3000;
        v.depthMax = 3000;
        const std::array<double, 3> origin{120, -40, 1000};
        CellView cv;
        CHECK(Mask::CellViewOf(v, origin, cv));
        Mask m;
        m.Build(Ground(), v);
        const double rel[4][3] = {{0, 0, -1000}, {300, -200, -1000}, {-750, 500, -900}, {10, 20, -50}};
        for (const auto& r : rel) {
            const double at[3] = {r[0] + origin[0], r[1] + origin[1], r[2] + origin[2]};
            int cx = 0, cy = 0;
            double depth = 0;
            const bool inside = m.CellOf(at, cx, cy, depth);
            const double x = cv.rowX[0] * r[0] + cv.rowX[1] * r[1] + cv.rowX[2] * r[2] + cv.rowX[3];
            const double y = cv.rowY[0] * r[0] + cv.rowY[1] * r[1] + cv.rowY[2] * r[2] + cv.rowY[3];
            const double d = cv.rowDepth[0] * r[0] + cv.rowDepth[1] * r[1] + cv.rowDepth[2] * r[2] + cv.rowDepth[3];
            CHECK(inside);
            CHECK(static_cast<int>(std::floor(x)) == cx && static_cast<int>(std::floor(y)) == cy);
            CHECK(std::abs(d - (depth - v.depthMin)) < 0.05);
        }
    }
    {  // a mask from the cell pass's cells keeps what they hold
        auto v = Overhead();
        v.depthMin = -1000;
        v.depthMax = 1000;
        std::array<float, cellsPerCascade> cells{};
        for (int cy = 14; cy <= 17; ++cy)
            for (int cx = 14; cx <= 17; ++cx) cells[static_cast<std::size_t>(cy * 32 + cx)] = 1001.0f;  // the ground: depth 0
        Mask m;
        m.BuildFromCells(cells, v);
        const double side[3] = {1500, 0, 100};
        CHECK(m.Ready() && m.Coverage() == 16);
        CHECK(!m.Rejects(above, 10));
        CHECK(m.Rejects(below, 10));
        CHECK(m.Rejects(side, 10));
    }
    {  // an unreadable tile or grid keeps everything
        auto g = Ground();
        g.maxDepth[5] = std::numeric_limits<float>::quiet_NaN();
        Mask m;
        m.Build(g, Overhead());
        CHECK(!m.Ready());
        CHECK(!m.Rejects(below, 50));
        auto truncated = Ground();
        truncated.minDepth.pop_back();
        m.Build(truncated, Overhead());
        CHECK(!m.Ready());
    }
    {  // a low sun: light depth grows along the light, away from the sun
        Mask m;
        m.Build(Ground(), Slanted());
        CHECK(m.Ready());
        const double high[3] = {0, 0, 300}, deep[3] = {0, 0, -300};
        CHECK(!m.Rejects(high, 50));
        CHECK(m.Rejects(deep, 50));
    }
    {  // the same view with the eye in the matrix instead of the origin
        auto g = Ground();
        g.viewProj = AbsoluteViewProj();
        Invert(g.viewProj, g.inverse);
        g.origin = {};
        Mask relative, absolute;
        relative.Build(Ground(), Overhead());
        absolute.Build(g, Overhead());
        CHECK(absolute.Ready());
        CHECK(absolute.Coverage() == relative.Coverage());
        CHECK(!absolute.Rejects(above, 50));
        CHECK(absolute.Rejects(below, 50));
    }
    {  // mixed sky + foreground tiles: hasSky preserves volumetric air behind foreground geometry
        auto mixed = Ground();
        mixed.hasSky.assign(mixed.minDepth.size(), 1);  // foreground ground depth, plus sky pixels in each tile
        const double deep[3] = {0, 0, -2500};
        Mask withoutSkyFlag, withSkyFlag;
        withoutSkyFlag.Build(Ground(), Overhead(), 0, 1e7);
        withSkyFlag.Build(mixed, Overhead(), 0, 1e7);
        CHECK(withoutSkyFlag.Ready() && withSkyFlag.Ready());
        CHECK(withoutSkyFlag.Rejects(deep, 10));   // ground blocks air without sky pixels
        CHECK(!withSkyFlag.Rejects(deep, 10));     // sky pixels let volumetric air reach deep
    }
    {  // a light view with no direction, or not orthographic, keeps everything and misses nothing
        auto v = Overhead();
        v.direction = {0, 0, 0};
        Mask m;
        m.Build(Ground(), v);
        CHECK(!m.Rejects(below, 50));
        CHECK(!m.Misses(outside, 50));
        auto p = Overhead();
        p.worldToLight[11] = 1;
        m.Build(Ground(), p);
        CHECK(!m.Rejects(below, 50));
        CHECK(!m.Misses(outside, 50));
    }
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("all passed\n");
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
