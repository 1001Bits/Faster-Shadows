// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace fps {
// DrawWorld's sun-cascade accumulate query, identical in OG (AccumulateSunShadowLight+0x31) and AE
// (MainRenderSetup+0x195): call CullingJob::QBatchEnabled; test al,al; je; cmp byte [rip+bShadows],0;
// je; mov rcx,[rip+St]; lea rdx,[rip+kCullingGroup]; mov rcx,[rcx+0x208] (the sun light).
struct SunAccumulateOperands { std::uintptr_t shadows, sceneNode, cullingGroup; };
inline constexpr std::size_t kSunAccumulateSiteBytes = 0x27;
inline std::optional<SunAccumulateOperands> DecodeSunAccumulateSite(const std::uint8_t* code, std::uintptr_t site) noexcept {
    const auto at = [code](std::size_t i, std::initializer_list<std::uint8_t> bytes) {
        std::size_t k = i;
        for (const auto byte : bytes) if (code[k++] != byte) return false;
        return true;
    };
    const auto rip = [code, site](std::size_t displacement, std::size_t next) {
        std::int32_t relative{};
        std::memcpy(&relative, code+displacement, sizeof(relative));
        return site+next+static_cast<std::uintptr_t>(static_cast<std::intptr_t>(relative));
    };
    if (!at(0x00, {0xE8}) || !at(0x05, {0x84, 0xC0, 0x74}) || !at(0x09, {0x80, 0x3D}) || code[0x0F] != 0x00 ||
        !at(0x10, {0x74}) || !at(0x12, {0x48, 0x8B, 0x0D}) || !at(0x19, {0x48, 0x8D, 0x15}) ||
        !at(0x20, {0x48, 0x8B, 0x89, 0x08, 0x02, 0x00, 0x00}))
        return std::nullopt;
    return SunAccumulateOperands{rip(0x0B, 0x10), rip(0x15, 0x19), rip(0x1C, 0x20)};
}
// BSUtilityShader::CreateCommandBuffer's shader map lookups (OG 0x28BBB10 from +0xF8; NG 0x20E50C0, 1.11.191 0x223A6C0, 1.11.221
// 0x223A7A0 and 1.11.240 0x22421D0 from +0xD0, the same code; Ghidra Combined 2026-11-15). The engine turns the pass's technique
// (BSRenderPass +0x48) into a vertex and a pixel shader id with two leaf calls, finds each in a BSTHashMap of the shader (OG
// without a lock, the later builds under the import call pair at +0x20 and +0x48) and dereferences the result without a null
// check. A pass built after its frame (the sun worker's deferred passes) can carry a technique whose variant was never made,
// and the build then crashes (1.11.240 at +0x5DA, 2026-11-14): the deferred build looks the variants up first. "??" bytes are
// call and import displacements; tools/verify_port.py checks both patterns against every runtime.
inline constexpr std::size_t kShaderMapSiteOg = 0xF8, kShaderMapSiteLater = 0xD0;
inline constexpr std::string_view kShaderMapPatternOg =
    "e8????????418bce8bd8e8????????448bc0498b47484885c0743d418b572cffca4823d348c1e2044803d0742b4839720874250f1f440000488b02391874"
    "11488b52084885d27410493b573875eaeb084c8be84885d275074c8badf0220000498b97d80000004c896c24404885d2743c418b8fbc000000ffc94923c8"
    "48c1e1044803ca7427483971087421488b014439007414488b49084885c97410493b8fc8000000";
inline constexpr std::string_view kShaderMapPatternLater =
    "e8????????8bce8bf8e8????????498d4e208985f82200004c89642438ff15????????498b86c00000004885c07443418b96a4000000ffca4823d748c1e2"
    "044803d0742e4c3962087428660f1f440000488b0239387414488b52084885d27412493b96b000000075e7eb074885d24c0f45e8498d4e20ff15????????"
    "498d4e48ff15????????4d8b86500100004d85c0744b418b8e340100008b95f8220000ffc94823ca48c1e1044903c874304c396108742a488b0139107414"
    "488b49084885c9741a493b8e4001000075e7eb0f4885c9498bd4480f45d04889542438498d4e48ff15????????";
inline bool MatchCodePattern(const std::uint8_t* code, std::string_view pattern) noexcept {
    const auto nibble = [](char c) noexcept -> int {
        if (c >= '0' && c <= '9') return c-'0';
        if (c >= 'a' && c <= 'f') return c-'a'+10;
        return -1;
    };
    for (std::size_t i = 0; i+1 < pattern.size(); i += 2) {
        if (pattern[i] == '?') continue;
        const int high = nibble(pattern[i]), low = nibble(pattern[i+1]);
        if (high < 0 || low < 0 || code[i/2] != static_cast<std::uint8_t>(high << 4 | low)) return false;
    }
    return true;
}
struct ShaderMapTable { std::uint32_t entries, capacity, end; };  // BSUtilityShader offsets of one map
struct ShaderMapSite {
    std::uintptr_t vertexId, pixelId;  // technique -> shader id, the two leaf functions the engine calls
    ShaderMapTable vertex, pixel;
    std::uintptr_t enterSlot, leaveSlot;  // the lock calls' import slots; 0: the maps take no lock (OG)
    std::uint32_t vertexLock, pixelLock;
};
// function: CreateCommandBuffer's code, address: where it is loaded.
inline std::optional<ShaderMapSite> DecodeShaderMapSite(const std::uint8_t* function, std::uintptr_t address) noexcept {
    const auto target = [function, address](std::size_t site, std::size_t displacement) {
        std::int32_t relative{};
        std::memcpy(&relative, function+site+displacement, sizeof(relative));
        return address+site+displacement+4+static_cast<std::uintptr_t>(static_cast<std::intptr_t>(relative));
    };
    if (MatchCodePattern(function+kShaderMapSiteLater, kShaderMapPatternLater)) {
        const auto at = kShaderMapSiteLater;
        const auto enter = target(at, 31), leave = target(at, 120);
        if (enter == leave || target(at, 130) != enter || target(at, 227) != leave) return std::nullopt;
        return ShaderMapSite{target(at, 1), target(at, 10), {0xC0, 0xA4, 0xB0}, {0x150, 0x134, 0x140}, enter, leave, 0x20, 0x48};
    }
    if (MatchCodePattern(function+kShaderMapSiteOg, kShaderMapPatternOg)) {
        const auto at = kShaderMapSiteOg;
        return ShaderMapSite{target(at, 1), target(at, 11), {0x48, 0x2C, 0x38}, {0xD8, 0xBC, 0xC8}, 0, 0, 0, 0};
    }
    return std::nullopt;
}
// The engine's lookup: bucket (capacity-1) & id of 16-byte {value, next} slots, empty when next is null, the chain ending at a
// null next or the map's end sentinel; a value starts with its id. The shader's entry for id, or null where the engine crashes.
inline const void* FindShaderMapEntry(const std::byte* shader, const ShaderMapTable& map, std::uint32_t id) noexcept {
    if (!shader) return nullptr;
    const auto load = [](const std::byte* at, auto value) {
        std::memcpy(&value, at, sizeof(value));
        return value;
    };
    const auto* const entries = load(shader+map.entries, static_cast<const std::byte*>(nullptr));
    if (!entries) return nullptr;
    const auto capacity = load(shader+map.capacity, std::uint32_t{});
    if (!capacity) return nullptr;
    const auto* slot = entries+(static_cast<std::size_t>((capacity-1) & id) << 4);
    if (!load(slot+8, static_cast<const std::byte*>(nullptr))) return nullptr;
    const auto* const end = load(shader+map.end, static_cast<const std::byte*>(nullptr));
    for (;;) {
        const auto* const value = load(slot, static_cast<const std::byte*>(nullptr));
        if (value && load(value, std::uint32_t{}) == id) return value;
        slot = load(slot+8, static_cast<const std::byte*>(nullptr));
        if (!slot || slot == end) return nullptr;
    }
}
} // namespace fps
