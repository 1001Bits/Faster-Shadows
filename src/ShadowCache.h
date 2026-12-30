// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cmath>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fps {
// Static shadow cache (StaticShadowCache): whether a shadow pass draws a caster that may have moved,
// so it must draw on every frame rather than come from the cached slice. Layout (Ghidra Combined,
// 2026-10-23): BSRenderPass +0x10 shader property, +0x18 BSGeometry; NiAVObject world +0x70 and
// previous world +0xC0 (UpdateWorldData copies world into previous world before it updates);
// BSGeometry skin instance +0x140; shader property flags +0x30. Anything unreadable counts as moving.
inline constexpr std::size_t passProperty = 0x10, passGeometry = 0x18;
inline constexpr std::size_t geometryWorld = 0x70, geometryPreviousWorld = 0xC0, transformBytes = 0x40;
inline constexpr std::size_t geometrySkin = 0x140, propertyFlagsOffset = 0x30;

// Whether two NiTransforms differ in value: the 3x3 rotation (rows of four floats, the fourth lane unused and free to
// hold anything), translation and scale, compared as numbers within a little play. A byte compare also saw a -0 for a 0
// and the physics engine's settling of loose items at rest (lab 2026-11-02: a bottle moved by 0.016 units and turned by 0.0007 radians, a lamp's
// glow mesh by nothing at all), so still casters counted as moving. Shadows cannot show changes this small.
inline constexpr float transformTurn = 1e-3f, transformShift = 0.1f, transformScale = 1e-4f;  // about 0.06 degrees
inline bool TransformChanged(const std::byte* a, const std::byte* b) noexcept {
    const auto at = [](const std::byte* t, std::size_t index) { float v; std::memcpy(&v, t + index * 4, 4); return v; };
    const auto beyond = [](float x, float y, float limit) { return !(std::abs(x - y) <= limit); };  // NaN: changed
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t column = 0; column < 3; ++column)
            if (beyond(at(a, row * 4 + column), at(b, row * 4 + column), transformTurn)) return true;
    for (std::size_t axis = 12; axis < 15; ++axis)
        if (beyond(at(a, axis), at(b, axis), transformShift)) return true;
    return beyond(at(a, 15), at(b, 15), transformScale);
}
inline bool MovingCaster(const std::byte* pass, std::uint64_t skinnedFlag) noexcept {
    if (!pass) return true;
    const std::byte* geometry{};
    std::memcpy(&geometry, pass + passGeometry, sizeof(geometry));
    if (!geometry) return true;
    const void* skin{};
    std::memcpy(&skin, geometry + geometrySkin, sizeof(skin));
    if (skin) return true;
    const std::byte* property{};
    std::memcpy(&property, pass + passProperty, sizeof(property));
    if (property) {
        std::uint64_t flags{};
        std::memcpy(&flags, property + propertyFlagsOffset, sizeof(flags));
        if (flags & skinnedFlag) return true;
    }
    return TransformChanged(geometry + geometryWorld, geometry + geometryPreviousWorld);
}

// Leftover passes (2026-11-13; Ghidra Combined on all five desktop runtimes, tools/verify_port.py LEFTOVER_SITES). A shadow map's
// BSShaderAccumulator draws its queued passes in FinishAccumulating_ShadowMapOrMask, the finish handler of render modes 13 and 15
// to 17. Its batch renderer (accumulator +0xC8) keeps the first and last pass group of each shader type's list (13 pairs from
// renderer +0x2E0, 0xFFFF for none; BSBatchRenderer::QHasActivePasses reads the first). The handler draws the BSUtilityShader list
// (type 1: accumulator +0x3B0) unless it is empty, then geometry group 9 (accumulator +0x420 + 9*8), where
// RegisterObject_ShadowMapOrMask puts passes of kind 0xB (BSRenderPass +0x4C): unless the group keeps a persistent list (its flags
// +0x20, bit 0), its own batch renderer (the group's first field) holds them in the same 13 lists. RenderBatches empties a list it
// drew only when its renderer's auto-clear byte (+0x350; accumulator +0x418) is set; without it the passes stay for every draw by
// design and are not left over. True when the accumulator holds passes that its next draw would draw and let go.
namespace queued {
inline constexpr std::size_t renderer = 0xC8, lists = 0x2E0, autoClear = 0x350, listCount = 13, utilityList = 1;
inline constexpr std::size_t groups = 0x420, shadowGroup = 9, groupFlags = 0x20;
inline constexpr std::uint32_t none = 0xFFFF;
}
inline bool ShadowPassesQueued(const std::byte* accumulator) noexcept {
    if (!accumulator) return false;
    const auto list = [](const std::byte* batchRenderer, std::size_t index) {
        std::uint32_t first{};
        std::memcpy(&first, batchRenderer + queued::lists + index * 8, sizeof(first));
        return first;
    };
    const auto* own = accumulator + queued::renderer;
    if (std::to_integer<std::uint8_t>(own[queued::autoClear]) && list(own, queued::utilityList) != queued::none) return true;
    const std::byte* group{};
    std::memcpy(&group, accumulator + queued::groups + queued::shadowGroup * 8, sizeof(group));
    if (!group || (std::to_integer<std::uint8_t>(group[queued::groupFlags]) & 1)) return false;
    const std::byte* batchRenderer{};
    std::memcpy(&batchRenderer, group, sizeof(batchRenderer));
    if (!batchRenderer || !std::to_integer<std::uint8_t>(batchRenderer[queued::autoClear])) return false;
    for (std::size_t index = 0; index < queued::listCount; ++index)
        if (list(batchRenderer, index) != queued::none) return true;
    return false;
}

// What a held cascade's copy was built from: the geometry of every unmoving pass that went into it. On a reused frame
// a caster from the copy that now moves would leave its old shadow in it, an unmoving one the copy lacks (new, or one
// that stopped moving) would be in neither draw, and one missing from the frame (removed or culled) would still cast
// from the copy: each makes the copy stale. A moving caster draws on top every frame and never does.
class CacheContents {
    std::vector<const void*> unmoving_;
    std::size_t builtCount_{};
    std::uint64_t builtHash_{};
    std::size_t seen_{};
    std::uint64_t seenHash_{};
    bool changed_{};
    static std::uint64_t Mix(const void* geometry) noexcept {
        auto h = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(geometry));
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 27;
        h *= 0x94D049BB133111EBull;
        return h ^ (h >> 31);
    }
    bool InCopy(const void* geometry) const noexcept { return std::binary_search(unmoving_.begin(), unmoving_.end(), geometry); }
public:
    void BeginBuild() noexcept { unmoving_.clear(); builtCount_ = 0; builtHash_ = 0; }
    void Built(const void* geometry) { unmoving_.push_back(geometry); ++builtCount_; builtHash_ += Mix(geometry); }  // each unmoving pass drawn into the copy
    void EndBuild() {
        std::sort(unmoving_.begin(), unmoving_.end());
        unmoving_.erase(std::unique(unmoving_.begin(), unmoving_.end()), unmoving_.end());
    }
    void BeginReuse() noexcept { seen_ = 0; seenHash_ = 0; changed_ = false; }
    void Reused(bool moving, const void* geometry) noexcept {
        if (!InCopy(geometry)) changed_ |= !moving;
        else if (moving) changed_ = true;
        else { ++seen_; seenHash_ += Mix(geometry); }
    }
    bool Stale() const noexcept { return changed_ || seen_ != builtCount_ || seenHash_ != builtHash_; }
    // Lab LampMovers: a reuse that drew from part of the casters can only tell what it saw (nothing missing is checked).
    bool Changed() const noexcept { return changed_; }
};
}  // namespace fps
