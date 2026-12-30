// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace fps {
// Full-map cascade fit (FullMapFit, option FullFit; 2026-11-01). BSShadowDirectionalLight::UpdateCamerasI (OG 0x28CACC0,
// Ghidra Combined) fits each sun cascade's orthographic camera to the light-space box around its slice of the view, rounds
// the texel size to whole game units (ShadowMapData +0xC8), snaps the camera and the box's sides to that texel grid, and
// draws into the part of the map the box needs (rectangle +0xD0: 0, width, height, 0 texels). Turning changes that box on
// almost every frame, so a held copy of the cascade (the static shadow cache) rarely survives: the 2026-10-23 smoke run
// built 10210 copies and reused 13 while panning. Grown to the whole map at the same texel size, around the engine's box
// and on the same texel grid, the box keeps a margin the view's slice can move in while the camera holds. Its far plane
// gets slack too, so a deeper slice does not end the hold at once.
//
// The camera's projection and its cull planes are derived from the engine's own values for this frame's box, so they keep
// whatever conventions the engine uses: a projection row maps camera-space coordinate x to a*x + b, and the grown range
// keeps the clip values the old edges had at the new edges; a cull plane on a box side moves its constant by how far that
// side moved (its normal is the unit axis or its negation).
struct OrthoBox {
    float left{}, right{}, top{}, bottom{}, nearPlane{}, farPlane{};
};
struct FullMap {
    OrthoBox box{};
    std::uint32_t width{}, height{};  // texels, the map rectangle the grown box draws into
};
// The engine's box grown to `mapSize` texels on each side (whole texels, centred within a texel), the far plane by
// `farSlack` of the depth range. Nothing when the inputs do not describe a texel-snapped orthographic fit.
inline std::optional<FullMap> GrowToMap(const OrthoBox& fit, float texel, std::uint32_t width, std::uint32_t height,
                                        std::uint32_t mapSize, float farSlack) noexcept {
    const auto finite = [](float v) { return std::isfinite(v); };
    if (!finite(texel) || texel <= 0.0f || !finite(fit.left) || !finite(fit.right) || !finite(fit.top) ||
        !finite(fit.bottom) || !finite(fit.nearPlane) || !finite(fit.farPlane) || !(fit.right > fit.left) ||
        !(fit.top > fit.bottom) || !(fit.farPlane > fit.nearPlane) || !width || !height || width > mapSize ||
        height > mapSize || mapSize > 16384 || !finite(farSlack) || farSlack < 0.0f)
        return std::nullopt;
    const auto extraX = (mapSize - width) / 2, extraY = (mapSize - height) / 2;
    FullMap grown{};
    grown.box = fit;
    grown.box.left = fit.left - static_cast<float>(extraX) * texel;
    grown.box.right = grown.box.left + static_cast<float>(mapSize) * texel;
    grown.box.bottom = fit.bottom - static_cast<float>(extraY) * texel;
    grown.box.top = grown.box.bottom + static_cast<float>(mapSize) * texel;
    grown.box.farPlane = fit.farPlane + farSlack * (fit.farPlane - fit.nearPlane);
    grown.width = grown.height = mapSize;
    if (!(grown.box.left <= fit.left && grown.box.right >= fit.right && grown.box.bottom <= fit.bottom &&
          grown.box.top >= fit.top))
        return std::nullopt;  // the engine's box is wider than its rectangle says: not this engine's fit
    return grown;
}
// The row's linear part lies along `axis` (an orthographic projection row of that camera axis).
inline bool RowAlong(const std::array<float, 4>& row, const std::array<float, 3>& axis) noexcept {
    const float a = row[0]*axis[0] + row[1]*axis[1] + row[2]*axis[2];
    if (!std::isfinite(a) || a == 0.0f) return false;
    for (int i = 0; i < 3; ++i)
        if (!(std::abs(row[i] - a*axis[i]) <= 1e-4f * std::max(1.0f, std::abs(a)))) return false;
    return true;
}
// One projection row (m0..m2 linear, m3 constant) that maps axis coordinate x (axis . p - axis . origin) over [low, high]
// to clip values a*low + b .. a*high + b, rescaled to map [newLow, newHigh] onto the same two clip values.
inline std::array<float, 4> GrowRow(const std::array<float, 4>& row, const std::array<float, 3>& axis,
                                    const std::array<float, 3>& origin, float low, float high, float newLow,
                                    float newHigh) noexcept {
    const float a = row[0]*axis[0] + row[1]*axis[1] + row[2]*axis[2];
    const float b = row[0]*origin[0] + row[1]*origin[1] + row[2]*origin[2] + row[3];
    const float alpha = (high - low) / (newHigh - newLow);
    // New row: alpha*a on the axis, and b' with a'*newLow + b' == a*low + b.
    const float a2 = alpha * a;
    const float b2 = a*low + b - a2*newLow;
    std::array<float, 4> grown{};
    for (int i = 0; i < 3; ++i) grown[i] = alpha * row[i];
    grown[3] = b2 - (grown[0]*origin[0] + grown[1]*origin[1] + grown[2]*origin[2]);
    return grown;
}
// A cull plane (normal, constant) is the box side at `at` along `axis`, facing inward (sign +1: normal == axis, the low
// side; -1: normal == -axis, the high side), with its constant normal . (origin + axis*at).
inline bool IsSidePlane(const std::array<float, 4>& plane, const std::array<float, 3>& axis, const std::array<float, 3>& origin,
                        float at, float sign, float tolerance) noexcept {
    for (int i = 0; i < 3; ++i)
        if (!(std::abs(plane[i] - sign*axis[i]) <= 1e-3f)) return false;
    const float expected = sign * (axis[0]*origin[0] + axis[1]*origin[1] + axis[2]*origin[2] + at);
    return std::abs(plane[3] - expected) <= tolerance;
}
inline std::array<float, 4> MoveSidePlane(std::array<float, 4> plane, float from, float to, float sign) noexcept {
    plane[3] += sign * (to - from);
    return plane;
}
}  // namespace fps
