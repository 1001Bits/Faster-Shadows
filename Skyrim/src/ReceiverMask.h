// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once
#include "ReceiverDepth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace fss::receivers {
// One sun cascade's light space. Light depth is the distance along `direction`, the way the light travels: it grows away
// from the sun, so a caster can only shade receivers deeper than itself.
struct LightView {
    Matrix worldToLight{};                  // orthographic, laid out as Matrix; its x and y span the cascade's map
    std::array<double, 3> origin{};         // world position the matrix's space is relative to
    std::array<double, 3> direction{};      // from the sun into the scene, any length
    double minX{}, maxX{}, minY{}, maxY{};  // the cascade's extent in the matrix's x and y
    double margin{16.0};                    // game units a caster must lie past a cell's deepest receiver
    // The light depths the cascade's map holds. A receiver outside them compares against the map the same way whatever
    // was drawn into it (nearer: lit, deeper: shadowed), so it does not count.
    double depthMin{-std::numeric_limits<double>::infinity()}, depthMax{std::numeric_limits<double>::infinity()};
};

inline constexpr int maskSize = 32;

// A cascade's receiver mask: over its light-space extent, the deepest light depth of any receiver the camera saw, per cell.
// A caster whose bound reaches no marked cell, or lies past the deepest receiver of every cell it reaches, shades nothing
// on screen through this cascade (as of the grid's frame). Every doubt keeps the caster.
class Mask {
    static constexpr float empty = -std::numeric_limits<float>::infinity();
    std::array<float, maskSize * maskSize> deepest{};
    LightView view{};
    std::array<double, 3> axis{};  // direction, unit length
    double invW{};                 // 1 / worldToLight[15]
    double scaleX{}, scaleY{};     // cells per light-space unit
    double stretchX{}, stretchY{}; // light-space units per world unit of a bound's radius
    // Pre-baked world-to-cell rows (origin, invW, minX/Y and scaleX/Y folded in) for Rejects().
    std::array<double, 4> cellRowX{}, cellRowY{}, depthRow{};
    double cellStretchX{}, cellStretchY{};
    int coverage{};
    bool lightValid{}, ready{};

    bool SetLight(const LightView& light) noexcept {
        view = light;
        const auto& m = light.worldToLight;
        for (const double v : m)
            if (!std::isfinite(v)) return false;
        if (std::abs(m[3]) > 1e-12 || std::abs(m[7]) > 1e-12 || std::abs(m[11]) > 1e-12 || !(m[15] > 0.0)) return false;
        const auto& d = light.direction;
        const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!std::isfinite(length) || !(length > 0.0)) return false;
        axis = {d[0] / length, d[1] / length, d[2] / length};
        invW = 1.0 / m[15];
        scaleX = maskSize / (light.maxX - light.minX);
        scaleY = maskSize / (light.maxY - light.minY);
        stretchX = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]) * invW;
        stretchY = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) * invW;
        const double sx = scaleX * invW, sy = scaleY * invW;
        const auto& o = light.origin;
        const double ox = (-o[0] * m[0] - o[1] * m[4] - o[2] * m[8] + m[12]) * invW;
        const double oy = (-o[0] * m[1] - o[1] * m[5] - o[2] * m[9] + m[13]) * invW;
        cellRowX = {m[0] * sx, m[4] * sx, m[8] * sx, (ox - light.minX) * scaleX};
        cellRowY = {m[1] * sy, m[5] * sy, m[9] * sy, (oy - light.minY) * scaleY};
        depthRow = {axis[0], axis[1], axis[2], -(o[0] * axis[0] + o[1] * axis[1] + o[2] * axis[2])};
        cellStretchX = stretchX * scaleX;
        cellStretchY = stretchY * scaleY;
        for (const double v : {light.minX, light.minY, o[0], o[1], o[2], scaleX, scaleY, stretchX, stretchY, cellRowX[3], cellRowY[3], depthRow[3]})
            if (!std::isfinite(v)) return false;
        if (std::isnan(light.depthMin) || std::isnan(light.depthMax) || !(light.depthMax >= light.depthMin)) return false;
        return scaleX > 0.0 && scaleY > 0.0 && light.margin >= 0.0 && std::isfinite(light.margin);
    }
    static bool Usable(const Grid& g) noexcept {
        if (g.width == 0 || g.height == 0 || g.tileSize == 0 || g.columns == 0 || g.rows == 0) return false;
        if (static_cast<std::uint64_t>(g.columns - 1) * g.tileSize >= g.width || static_cast<std::uint64_t>(g.columns) * g.tileSize < g.width)
            return false;
        if (static_cast<std::uint64_t>(g.rows - 1) * g.tileSize >= g.height || static_cast<std::uint64_t>(g.rows) * g.tileSize < g.height)
            return false;
        const auto tiles = static_cast<std::size_t>(g.columns) * g.rows;
        if (g.minDepth.size() != tiles || g.maxDepth.size() != tiles) return false;
        for (std::size_t i = 0; i < 16; ++i)
            if (!std::isfinite(g.inverse[i])) return false;
        return std::isfinite(g.origin[0]) && std::isfinite(g.origin[1]) && std::isfinite(g.origin[2]);
    }
    void ToLight(const double p[3], double& x, double& y, double& depth) const noexcept {
        const double dx = p[0] - view.origin[0], dy = p[1] - view.origin[1], dz = p[2] - view.origin[2];
        const auto& m = view.worldToLight;
        x = (dx * m[0] + dy * m[4] + dz * m[8] + m[12]) * invW;
        y = (dx * m[1] + dy * m[5] + dz * m[9] + m[13]) * invW;
        depth = dx * axis[0] + dy * axis[1] + dz * axis[2];
    }
    // Clamped just outside the mask, so far-off values cannot overflow.
    static int CellCoord(double u) noexcept {
        return static_cast<int>(std::clamp(std::floor(u), -4.0, maskSize + 4.0));
    }
    static int Cell(double v, double min, double scale) noexcept {
        return CellCoord((v - min) * scale);
    }
    // The tile's pixels lie inside the frustum piece between its four corner rays and its two depths; the eight corners of
    // that piece bound it, and so do their light-space box and deepest light depth. False: unusable, keep everything.
    bool MarkTile(const Grid& g, std::uint32_t c, std::uint32_t r, double lo, double hi) noexcept {
        constexpr double step = 1.2e-7;  // the depth was stored rounded: about two steps of a 24-bit buffer
        lo = std::max(0.0, lo - step);
        hi = std::min(1.0, hi + step);
        const double xs[2] = {2.0 * c * g.tileSize / g.width - 1.0, 2.0 * std::min((c + 1) * g.tileSize, g.width) / g.width - 1.0};
        const double ys[2] = {1.0 - 2.0 * r * g.tileSize / g.height, 1.0 - 2.0 * std::min((r + 1) * g.tileSize, g.height) / g.height};
        const auto& m = g.inverse;
        // The piece's eight corners in light space: [ray][near or far end], x, y, depth.
        double corner[4][2][3];
        int k = 0;
        for (const double x : xs) {
            for (const double y : ys) {
                for (int end = 0; end < 2; ++end) {
                    const double d = end ? hi : lo;
                    const double w = x * m[3] + y * m[7] + d * m[11] + m[15];
                    if (!(w > 0.0) || !std::isfinite(w)) return false;
                    const double p[3] = {(x * m[0] + y * m[4] + d * m[8] + m[12]) / w + g.origin[0],
                                         (x * m[1] + y * m[5] + d * m[9] + m[13]) / w + g.origin[1],
                                         (x * m[2] + y * m[6] + d * m[10] + m[14]) / w + g.origin[2]};
                    auto& c3 = corner[k][end];
                    ToLight(p, c3[0], c3[1], c3[2]);
                    if (!std::isfinite(c3[0]) || !std::isfinite(c3[1]) || !std::isfinite(c3[2])) return false;
                }
                ++k;
            }
        }
        // Only the part of the piece inside the map's depths counts: each corner ray clipped to them, and a whole end face
        // where any of its corners lies inside (the cut across a face stays within its corners). Light space is linear in
        // world space, so the clipped points bound that part.
        double minX = std::numeric_limits<double>::infinity(), maxX = -minX, minY = minX, maxY = -minX, deep = -minX;
        const auto add = [&](double px, double py, double pd) {
            minX = std::min(minX, px);
            maxX = std::max(maxX, px);
            minY = std::min(minY, py);
            maxY = std::max(maxY, py);
            deep = std::max(deep, pd);
        };
        const auto inside = [this](double depth) { return depth >= view.depthMin && depth <= view.depthMax; };
        for (int ray = 0; ray < 4; ++ray) {
            const auto& a = corner[ray][0];
            const auto& b = corner[ray][1];
            double t0 = 0.0, t1 = 1.0;
            const double span = b[2] - a[2];
            if (std::abs(span) < 1e-9) {
                if (!inside(a[2])) continue;
            } else {
                double ta = (view.depthMin - a[2]) / span, tb = (view.depthMax - a[2]) / span;
                if (ta > tb) std::swap(ta, tb);
                t0 = std::max(t0, ta);
                t1 = std::min(t1, tb);
                if (!(t0 <= t1)) continue;
            }
            for (const double t : {t0, t1}) add(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + span * t);
        }
        for (int end = 0; end < 2; ++end) {
            bool touches = false;
            double low = std::numeric_limits<double>::infinity(), high = -low;
            for (int ray = 0; ray < 4; ++ray) {
                touches = touches || inside(corner[ray][end][2]);
                low = std::min(low, corner[ray][end][2]);
                high = std::max(high, corner[ray][end][2]);
            }
            if (touches || (low < view.depthMin && high > view.depthMax))  // a corner inside, or the face spans the depths
                for (int ray = 0; ray < 4; ++ray) add(corner[ray][end][0], corner[ray][end][1], corner[ray][end][2]);
        }
        if (!std::isfinite(deep)) return true;  // the piece lies wholly outside the map's depths
        deep = std::min(deep, view.depthMax);
        const float deepF = static_cast<float>(deep);
        const int x0 = std::max(Cell(minX, view.minX, scaleX), 0), x1 = std::min(Cell(maxX, view.minX, scaleX), maskSize - 1);
        const int y0 = std::max(Cell(minY, view.minY, scaleY), 0), y1 = std::min(Cell(maxY, view.minY, scaleY), maskSize - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) deepest[y * maskSize + x] = std::max(deepest[y * maskSize + x], deepF);
        return true;
    }
    // The air the camera saw between view depths `from` and `to` (game units), as receivers too: volumetric lighting
    // samples the cascade there. Tiles in groups of 4 x 4, each group's frustum piece cut into slices along the view; every
    // slice is bounded by its eight corners like a tile. False: unusable, keep everything.
    bool MarkAir(const Grid& g, double from, double to) noexcept {
        if (g.reversed) return false;
        const auto& m = g.inverse;
        const auto& v = g.viewProj;
        const double cellWorld = std::min((view.maxX - view.minX) / maskSize / std::max(stretchX, 1e-12),
                                          (view.maxY - view.minY) / maskSize / std::max(stretchY, 1e-12));
        const bool haveSkyFlags = g.hasSky.size() == g.maxDepth.size();
        constexpr std::uint32_t group = 4;
        for (std::uint32_t r0 = 0; r0 < g.rows; r0 += group) {
            for (std::uint32_t c0 = 0; c0 < g.columns; c0 += group) {
                const std::uint32_t r1 = std::min(r0 + group, g.rows), c1 = std::min(c0 + group, g.columns);
                double hi = 0.0;
                for (std::uint32_t r = r0; r < r1; ++r)
                    for (std::uint32_t c = c0; c < c1; ++c) {
                        const auto idx = static_cast<std::size_t>(r) * g.columns + c;
                        if (haveSkyFlags && g.hasSky[idx]) hi = 1.0;
                        else hi = std::max(hi, static_cast<double>(g.maxDepth[idx]));
                    }
                hi = std::min(1.0, hi + 1.2e-7);
                const double xs[2] = {2.0 * c0 * g.tileSize / g.width - 1.0, 2.0 * std::min(c1 * g.tileSize, g.width) / g.width - 1.0};
                const double ys[2] = {1.0 - 2.0 * r0 * g.tileSize / g.height, 1.0 - 2.0 * std::min(r1 * g.tileSize, g.height) / g.height};
                // The four corner rays from the near plane to the group's deepest depth, with their view depths.
                std::array<std::array<double, 3>, 4> nearPoint{}, farPoint{};
                std::array<double, 4> nearZ{}, farZ{};
                double zA = to, zB = from;
                int k = 0;
                for (const double x : xs) {
                    for (const double y : ys) {
                        for (int end = 0; end < 2; ++end) {
                            const double d = end ? hi : 0.0;
                            const double w = x * m[3] + y * m[7] + d * m[11] + m[15];
                            if (!(w > 0.0) || !std::isfinite(w)) return false;
                            const std::array<double, 3> p{(x * m[0] + y * m[4] + d * m[8] + m[12]) / w, (x * m[1] + y * m[5] + d * m[9] + m[13]) / w,
                                                          (x * m[2] + y * m[6] + d * m[10] + m[14]) / w};
                            const double z = p[0] * v[3] + p[1] * v[7] + p[2] * v[11] + v[15];
                            if (!std::isfinite(z)) return false;
                            (end ? farPoint : nearPoint)[k] = p;
                            (end ? farZ : nearZ)[k] = z;
                        }
                        if (!(farZ[k] > nearZ[k])) return false;
                        zA = std::min(zA, std::max(from, nearZ[k]));
                        zB = std::max(zB, std::min(to, farZ[k]));
                        ++k;
                    }
                }
                if (!(zB > zA)) continue;  // the group's view ends before the range or starts past it
                const int slices = static_cast<int>(std::clamp(std::ceil((zB - zA) / (4.0 * cellWorld)), 1.0, 8.0));
                for (int s = 0; s < slices; ++s) {
                    const double za = zA + (zB - zA) * s / slices, zb = zA + (zB - zA) * (s + 1) / slices;
                    double minX = std::numeric_limits<double>::infinity(), maxX = -minX, minY = minX, maxY = -minX, deep = -minX, shallow = minX;
                    for (int ray = 0; ray < 4; ++ray) {
                        for (const double z : {za, zb}) {
                            const double t = std::clamp((z - nearZ[ray]) / (farZ[ray] - nearZ[ray]), 0.0, 1.0);
                            const double p[3] = {nearPoint[ray][0] + (farPoint[ray][0] - nearPoint[ray][0]) * t + g.origin[0],
                                                 nearPoint[ray][1] + (farPoint[ray][1] - nearPoint[ray][1]) * t + g.origin[1],
                                                 nearPoint[ray][2] + (farPoint[ray][2] - nearPoint[ray][2]) * t + g.origin[2]};
                            double lx, ly, ld;
                            ToLight(p, lx, ly, ld);
                            if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(ld)) return false;
                            minX = std::min(minX, lx);
                            maxX = std::max(maxX, lx);
                            minY = std::min(minY, ly);
                            maxY = std::max(maxY, ly);
                            deep = std::max(deep, ld);
                            shallow = std::min(shallow, ld);
                        }
                    }
                    if (deep < view.depthMin || shallow > view.depthMax) continue;
                    deep = std::min(deep, view.depthMax);
                    const float deepF = static_cast<float>(deep);
                    const int x0 = std::max(Cell(minX, view.minX, scaleX), 0), x1 = std::min(Cell(maxX, view.minX, scaleX), maskSize - 1);
                    const int y0 = std::max(Cell(minY, view.minY, scaleY), 0), y1 = std::min(Cell(maxY, view.minY, scaleY), maskSize - 1);
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x) deepest[y * maskSize + x] = std::max(deepest[y * maskSize + x], deepF);
                }
            }
        }
        return true;
    }
    bool Footprint(const double center[3], double radius, double& x, double& y, double& ex, double& ey, double& depth) const noexcept {
        if (!lightValid || !center || !std::isfinite(radius) || !(radius >= 0.0)) return false;
        ToLight(center, x, y, depth);
        ex = radius * stretchX;
        ey = radius * stretchY;
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(depth) && std::isfinite(ex) && std::isfinite(ey);
    }

public:
    // With no readback yet, or an unreadable one, the mask keeps every caster. airTo > airFrom: the air seen between those
    // view depths counts as receivers too (see MarkAir).
    void Build(const Grid& grid, const LightView& light, double airFrom = 0.0, double airTo = 0.0) noexcept {
        deepest.fill(empty);
        coverage = 0;
        ready = false;
        lightValid = SetLight(light);
        if (!lightValid || !Usable(grid)) return;
        const double sky = grid.FarDepth();
        for (std::uint32_t r = 0; r < grid.rows; ++r) {
            for (std::uint32_t c = 0; c < grid.columns; ++c) {
                const auto i = static_cast<std::size_t>(r) * grid.columns + c;
                const double lo = grid.minDepth[i], hi = grid.maxDepth[i];
                if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi) return;
                if (lo == sky && hi == sky) continue;  // nothing there to receive a shadow
                if (!MarkTile(grid, c, r, lo, hi)) return;
            }
        }
        if (airTo > airFrom && !MarkAir(grid, airFrom, airTo)) return;
        for (const float d : deepest) coverage += d != empty;
        ready = true;
    }
    // The bound (a world-space sphere) lies wholly outside the cascade's light-space extent.
    [[nodiscard]] bool Misses(const double center[3], double radius) const noexcept {
        double x, y, ex, ey, depth;
        if (!Footprint(center, radius, x, y, ex, ey, depth)) return false;
        return x + ex < view.minX || x - ex > view.maxX || y + ey < view.minY || y - ey > view.maxY;
    }
    // The caster cannot shade any receiver the camera saw.
    [[nodiscard]] bool Rejects(const double center[3], double radius) const noexcept {
        if (!ready || !center || !(radius >= 0.0) || !std::isfinite(radius)) return false;
        const double px = center[0], py = center[1], pz = center[2];
        const double ux = px * cellRowX[0] + py * cellRowX[1] + pz * cellRowX[2] + cellRowX[3];
        const double uy = px * cellRowY[0] + py * cellRowY[1] + pz * cellRowY[2] + cellRowY[3];
        const double depth = px * depthRow[0] + py * depthRow[1] + pz * depthRow[2] + depthRow[3];
        const double ex = radius * cellStretchX;
        const double ey = radius * cellStretchY;
        if (!std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(depth) || !std::isfinite(ex) || !std::isfinite(ey)) return false;
        // One cell more on each side: the shadow filter, sub-pixel camera jitter and rounding.
        const int x0 = std::max(CellCoord(ux - ex) - 1, 0), x1 = std::min(CellCoord(ux + ex) + 1, maskSize - 1);
        const int y0 = std::max(CellCoord(uy - ey) - 1, 0), y1 = std::min(CellCoord(uy + ey) + 1, maskSize - 1);
        if (x0 > x1 || y0 > y1) return false;  // wholly outside the mask: nothing to judge it by
        const float threshold = static_cast<float>(depth - radius - view.margin);  // nearest point minus margin
        if (!std::isfinite(threshold)) return false;
        for (int cy = y0; cy <= y1; ++cy) {
            const float* row = deepest.data() + cy * maskSize;
            for (int cx = x0; cx <= x1; ++cx)
                if (!(threshold > row[cx])) return false;
        }
        return true;
    }
    // The cell pass's view of a light space, for positions relative to `origin` (the Grid's); false when unusable.
    [[nodiscard]] static bool CellViewOf(const LightView& light, const std::array<double, 3>& origin, CellView& out) noexcept {
        Mask probe;
        if (!probe.SetLight(light) || !std::isfinite(light.depthMin) || !std::isfinite(light.depthMax)) return false;
        const auto& m = light.worldToLight;
        const double d[3]{origin[0] - light.origin[0], origin[1] - light.origin[1], origin[2] - light.origin[2]};
        const double x0 = (d[0] * m[0] + d[1] * m[4] + d[2] * m[8] + m[12]) / m[15], y0 = (d[0] * m[1] + d[1] * m[5] + d[2] * m[9] + m[13]) / m[15];
        const double sx = probe.scaleX / m[15], sy = probe.scaleY / m[15];
        const auto& a = probe.axis;
        const double rows[3][4]{{m[0] * sx, m[4] * sx, m[8] * sx, (x0 - light.minX) * probe.scaleX},
                                {m[1] * sy, m[5] * sy, m[9] * sy, (y0 - light.minY) * probe.scaleY},
                                {a[0], a[1], a[2], d[0] * a[0] + d[1] * a[1] + d[2] * a[2] - light.depthMin}};
        for (int r = 0; r < 3; ++r) {
            auto& row = r == 0 ? out.rowX : r == 1 ? out.rowY : out.rowDepth;
            for (int k = 0; k < 4; ++k) {
                if (!std::isfinite(rows[r][k])) return false;
                row[static_cast<std::size_t>(k)] = static_cast<float>(rows[r][k]);
            }
        }
        out.span = static_cast<float>(light.depthMax - light.depthMin);
        return std::isfinite(out.span) && out.span > 0.0f;
    }
    // From the cell pass: one cascade's Grid::cells, filled with CellViewOf(light, ...).
    void BuildFromCells(const std::array<float, cellsPerCascade>& cells, const LightView& light) noexcept {
        static_assert(cellsPerSide == maskSize);
        deepest.fill(empty);
        coverage = 0;
        ready = false;
        lightValid = SetLight(light);
        if (!lightValid || !std::isfinite(light.depthMin)) return;
        for (std::size_t i = 0; i < cells.size(); ++i) {
            const double v = cells[i];
            if (std::isfinite(v) && v >= 1.0) deepest[i] = static_cast<float>(light.depthMin + (v - 1.0));
        }
        for (const float d : deepest) coverage += d != empty;
        ready = true;
    }
    // The air seen between view depths `from` and `to` on top of a built mask (see MarkAir); unusable: keeps everything.
    void AddAir(const Grid& grid, double from, double to) noexcept {
        if (!ready || !(to > from)) return;
        if (!Usable(grid) || !MarkAir(grid, from, to)) {
            ready = false;
            return;
        }
        coverage = 0;
        for (const float d : deepest) coverage += d != empty;
    }
    // Diagnostics: the cell a world point falls in and its light depth; false outside the mask.
    bool CellOf(const double p[3], int& cx, int& cy, double& depth) const noexcept {
        if (!lightValid) return false;
        double x, y;
        ToLight(p, x, y, depth);
        cx = Cell(x, view.minX, scaleX);
        cy = Cell(y, view.minY, scaleY);
        return cx >= 0 && cx < maskSize && cy >= 0 && cy < maskSize;
    }
    // Diagnostics: the deepest receiver seen in a cell (-infinity: none).
    [[nodiscard]] double Deepest(int cx, int cy) const noexcept { return deepest[cy * maskSize + cx]; }
    // Diagnostics: whether Rejects tests the cell for this bound, and the bound's light depth nearest the sun.
    bool Covers(const double center[3], double radius, int cx, int cy, double& nearest) const noexcept {
        double x, y, ex, ey, depth;
        if (!Footprint(center, radius, x, y, ex, ey, depth)) return false;
        nearest = depth - radius;
        const int x0 = std::max(Cell(x - ex, view.minX, scaleX) - 1, 0), x1 = std::min(Cell(x + ex, view.minX, scaleX) + 1, maskSize - 1);
        const int y0 = std::max(Cell(y - ey, view.minY, scaleY) - 1, 0), y1 = std::min(Cell(y + ey, view.minY, scaleY) + 1, maskSize - 1);
        return cx >= x0 && cx <= x1 && cy >= y0 && cy <= y1;
    }
    [[nodiscard]] int Coverage() const noexcept { return coverage; }
    [[nodiscard]] bool Ready() const noexcept { return ready; }
};
}  // namespace fss::receivers
