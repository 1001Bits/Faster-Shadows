// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Lab-only experiments (2026-11-11, ideas taken from Draw Calls Reducer 1.0.6 and, for the lamp ones, from Starfield's
// renderer; timed before any of them ships). Each one
// is off unless the private launch names it in FPS_BENCH_EXPERIMENTS (comma-separated names below) AND the LabExperiment
// option bit is on, so a lab A/B switches the named experiments on and off at runtime with that one bit. The shipped
// INI never sets the bit, and a launch without the variable selects nothing. Some of them ship on by default (Promoted below).
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <string_view>
#include <vector>

namespace fps::lab {
enum class Experiment : std::uint8_t {
    ReceiverMasks,      // the sun's Umbra receiver mask built by helper threads into private masks, merged by per-cell max
    UmbraEightJobs,     // the main view's Umbra portal query in 8 background jobs instead of 4
    Occlusion384,       // Umbra's accurate-occlusion threshold 384 instead of the engine's value (768), as DCR 1.0.6 sets it
    MainViewBatch,      // the engine's batched culling (bCullingBatch) for DrawWorld::MainAccum only, restored after it
    ChunkWorker,        // dynamic-object query workers take objects in chunks instead of one at a time
    CallbackFilter,     // visibility callbacks skipped for objects that cannot have one
    VisibleList,        // the Umbra visible list read by a word scan instead of per-object index calls
    SecondaryWorkers,   // the query job lists may use the engine's secondary job threads
    BulkQueue,          // DCR's bulk queue mode for dynamic-object queries
    FastAabb,           // DCR's fast box test at the dynamic camera query sites
    ShadowEarlyBounds,  // DCR's early bounds test at the dynamic shadow query sites
    SunSimd,            // the sun query's plane tests four planes per vector
    SunMemo,            // the sun query's predicate results memoized per frame
    QueryJobs,          // extra engine jobs for the dynamic-object queries beside the engine's three
    // Lamp refresh scheduling after Starfield's renderer (LampCache.h LampSchedule, LampCoverageSample; 2026-11-11):
    LampBudget,         // frames that redraw a middle or far sun cascade leave lamp refreshes to frames that keep them (a budget)
    LampQueue,          // at most N lamp refreshes a frame, the lamps waiting longest first
    LampCoverage,       // lamps small or far on screen (their reach, smoothed over about 32 frames) refresh less often
    // Persistent lamp maps after Starfield's renderer (design 2026-11-11, scratchpad lampslices\design.txt):
    LampSlices,         // a reused lamp's light pass samples its copy through a view of it; nothing goes back into the shared slices
    // After Starfield's renderer (2026-11-11, scratchpad sf5-work\impl-sf5.txt):
    SerialSmall,        // the lab's job splits (umbra8, queryjobs) keep the engine's jobs while the work is small
    FarSkinned,         // no skinned casters in the far sun cascade(s), as Starfield's per-cascade "no skinned geometry"
    // After Fallout 76's renderer (2026-11-11, scratchpad fo76-exp-work\impl-fo76.txt):
    CascadeCasters,     // the sun caster query also gives each caster's cascade mask; a held cascade culls only its own casters
    RainSlice,          // the rain occlusion map renders every few frames, its matrix every frame (bUseTimeSlicedRainOcclusion)
    LampMovers,         // a split lamp's reuse frame culls only the roots that can move (76's second lamp culling group)
    FarNoAlpha,         // far sun cascades draw their casters without alpha testing (iFirstShadowSplitWithoutAlphaTest)
    // After Draw Calls Reducer 1.0.7:
    PrevisIsolate,      // the sun cull worker's previs off-switch stays on its own thread (promoted: IsolateWorkerPrevis)
    LampOffscreen,      // a shadowed lamp whose light lies wholly outside the view skips its cull and draw (promoted: SkipOffscreen)
    LampMovedObjects,   // a followed object that moves under a lamp's copy is drawn on top of it (the character split) until it settles
    LampActor3D,        // a reused lamp refreshes when a character near it changed its 3D (an equipment swap) since the copy
    // Diagnostic probe:
    ClaimIds,           // the sun caster merge leaves out every static previs caster id (an upper bound of the contract's id filter)
    // The clock-running night of 2026-11-18: the game's own sun slides wait like the slowed and smoothed suns do.
    SunSlide,           // kept cascades wait through the game's one-second sun slides up to 0.05 degrees (promoted: SunSlideTolerance)
    // Fort Hagen at 4K (2026-11-18, Draw Calls Reducer 1.0.7 6% ahead where the graphics card limits the frame):
    GpuBoundLamps,      // reused lamps refresh less often while Present waits on the GPU (LampCache.h GpuBoundDetector; OG lab)
    // After Draw Calls Reducer 1.0.8's previs-async: the last free bit.
    RainSkip,           // the rain part of DoQuery skipped on frames rain slicing keeps its map (ShadowHooks.cpp rainskip)
    Count
};
inline constexpr std::array<std::string_view, static_cast<std::size_t>(Experiment::Count)> experimentNames{
    "receivermasks", "umbra8", "occlusion384", "mainbatch", "chunkworker", "callbackfilter", "visiblelist",
    "secondaryworkers", "bulkqueue", "fastaabb", "shadowearlybounds", "sunsimd", "sunmemo", "queryjobs",
    "lampbudget", "lampqueue", "lampcoverage", "lampslices", "serialsmall", "farskinned", "cascadecasters", "rainslice",
    "lampmovers", "farnoalpha", "previsisolate", "lampoffscreen", "lampmoved", "lampactor3d", "claimids", "sunslide",
    "gpulamps", "rainskip"};

// The experiments a comma-separated list names (case-sensitive, spaces around names ignored). An unknown name selects
// nothing at all, so a typing error never times a different set than the one asked for.
inline std::uint32_t ParseExperiments(std::string_view list) noexcept {
    std::uint32_t selected = 0;
    while (!list.empty()) {
        const auto comma = list.find(',');
        auto name = list.substr(0, comma);
        while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
        while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
        if (!name.empty()) {
            std::size_t index = 0;
            while (index < experimentNames.size() && experimentNames[index] != name) ++index;
            if (index == experimentNames.size()) return 0;
            selected |= 1u << index;
        }
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return selected;
}

// Set once at startup from FPS_BENCH_EXPERIMENTS (private lab build only); 0 in a shipped DLL.
inline std::atomic<std::uint32_t> selectedExperiments{0};

inline bool Selected(Experiment experiment) noexcept {
    return (selectedExperiments.load(std::memory_order_relaxed) >> static_cast<unsigned>(experiment)) & 1u;
}
// `mask` is the current option mask; LabExperiment is its bit for these experiments (ShadowOptimizations.h).
inline bool Active(Experiment experiment, std::uint32_t mask, std::uint32_t labBit) noexcept {
    return (mask & labBit) != 0 && Selected(experiment);
}
// The experiments that ship on by default since the timing of 2026-11-12 (RainSlice, QueryJobs with ChunkWorker, LampSlices; their
// INI switches decide whether they install), LampOffscreen (2026-11-14, SkipOffscreen) and SunSlide (2026-11-18, [SunShadows]
// SunSlideTolerance; timed +2.7% at Diamond City with the clock running) and PrevisIsolate (2026-11-18, IsolateWorkerPrevis, a safety
// fix). Installed, one runs unless a lab launch names it: then the LabExperiment bit switches
// it, so its A/B windows compare it with the engine's way as they did before it shipped.
inline bool Promoted(Experiment experiment, std::uint32_t mask, std::uint32_t labBit) noexcept {
    return !Selected(experiment) || (mask & labBit) != 0;
}

// ReceiverMasks: slice `index` of `parts` over `count` receiver boxes is [SliceBegin(index), SliceBegin(index + 1)); the slices
// cover every box once, in order, and differ in size by at most one.
inline std::size_t SliceBegin(std::size_t count, std::size_t parts, std::size_t index) noexcept {
    if (!parts) return 0;
    return count / parts * index + count % parts * index / parts;
}
// cell = max(cell, private cell) for unsigned 16-bit cells. Umbra::ReceiverMask::addAABB raises each cell a box covers to the
// box's depth (max) and writes nothing else, so boxes rasterized into a grid that starts at zero and merged by this give the
// grid the same boxes would have given in place, whatever the order. SSE2: max(a, b) = a + saturating(b - a).
inline void MergeMaxU16(std::uint16_t* cells, const std::uint16_t* other, std::size_t count) noexcept {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m128i mine = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cells + i));
        const __m128i theirs = _mm_loadu_si128(reinterpret_cast<const __m128i*>(other + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(cells + i), _mm_add_epi16(mine, _mm_subs_epu16(theirs, mine)));
    }
    for (; i < count; ++i) cells[i] = std::max(cells[i], other[i]);
}
// UmbraEightJobs: the job split Umbra::Query::queryPortalVisibility accepts without job groups (1.10.163: 1 to 16 jobs, the
// index inside them); anything else returns at once with nothing drawn.
inline bool UmbraJobsValid(int index, int jobs) noexcept { return jobs >= 1 && jobs <= 16 && index >= 0 && index < jobs; }
// The self-check's comparison of two visibility bit arrays over `bits` objects (bits past the last object ignored).
struct BitDifference { std::uint64_t first, second, onlyFirst, onlySecond; };
inline BitDifference CompareBits(const std::uint32_t* first, const std::uint32_t* second, std::size_t bits) noexcept {
    BitDifference difference{};
    if (!first || !second) return difference;
    for (std::size_t word = 0; word * 32 < bits; ++word) {
        const std::uint32_t mask = bits - word * 32 >= 32 ? ~0u : (1u << (bits - word * 32)) - 1u;
        const std::uint32_t a = first[word] & mask, b = second[word] & mask;
        difference.first += static_cast<std::uint64_t>(std::popcount(a));
        difference.second += static_cast<std::uint64_t>(std::popcount(b));
        difference.onlyFirst += static_cast<std::uint64_t>(std::popcount(a & ~b));
        difference.onlySecond += static_cast<std::uint64_t>(std::popcount(b & ~a));
    }
    return difference;
}
// Engine byte checks: `pattern` is hex pairs ("48895c24"), "??" for a byte that may be anything (a call another hook owns);
// false for a malformed pattern. `code` must hold PatternBytes(pattern) bytes.
inline std::size_t PatternBytes(std::string_view pattern) noexcept { return pattern.size() / 2; }
inline bool MatchesPattern(const std::uint8_t* code, std::string_view pattern) noexcept {
    if (pattern.empty() || pattern.size() % 2) return false;
    const auto nibble = [](char c) noexcept -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < pattern.size(); i += 2) {
        if (pattern[i] == '?' && pattern[i + 1] == '?') continue;
        const int high = nibble(pattern[i]), low = nibble(pattern[i + 1]);
        if (high < 0 || low < 0 || code[i / 2] != static_cast<std::uint8_t>(high * 16 + low)) return false;
    }
    return true;
}
// Dynamic-object query loop (probe, chunkworker): a participant that reserved [first, first + chunk) from the shared cursor
// processes the records below `count` in it; every record is processed once whatever chunk each participant uses.
inline std::uint32_t ClaimEnd(std::uint32_t first, std::uint32_t chunk, std::uint32_t count) noexcept {
    return first >= count ? first : count - first < chunk ? count : first + chunk;
}
// Extra query jobs on NG 1.10.984 and the 1.11 builds, which inline BSDynamicObjectQueryManager::JobData's constructor (into the
// static initializer of the manager's JobData array) and Reset (into the manager's Reset). JobData (0xA0 bytes): the deferred
// light-task lists at +0x00 (tail pointer +0x08) and +0x38 (tail pointer +0x40), the records array +0x70 (size +0x80) and the
// bounds array +0x88 (size +0x98). The constructor's own stores: all zero but each list's tail pointer, which points at its head.
inline constexpr std::size_t queryJobDataBytes = 0xA0;
inline void ConstructQueryJobData(std::byte* data) noexcept {
    std::memset(data, 0, queryJobDataBytes);
    std::byte* const adds = data;
    std::byte* const removals = data + 0x38;
    std::memcpy(data + 0x08, &adds, sizeof(adds));
    std::memcpy(data + 0x40, &removals, sizeof(removals));
}
// Reset's array part, after the lists' own reset: an array that has storage is emptied (its size zeroed), one without is left.
inline void ClearQueryJobDataArrays(std::byte* data) noexcept {
    constexpr std::size_t arrays[2][2]{{0x70, 0x80}, {0x88, 0x98}};
    for (const auto& array : arrays) {
        void* storage{};
        std::memcpy(&storage, data + array[0], sizeof(storage));
        if (!storage) continue;
        const std::uint32_t empty = 0;
        std::memcpy(data + array[1], &empty, sizeof(empty));
    }
}
// CallbackFilter: a Bloom filter (8192 bits, two probes) over the keys of BSPreCulledObjects::ObjToCallbackMap. A key it does not
// contain is certainly not in the map, so TrackVisibility would do nothing for it; one it contains may be (about 1-2% false
// positives at 500 keys, which then take the engine's call as before).
struct KeyFilter {
    static constexpr std::uint32_t bits = 8192;
    std::array<std::uint64_t, bits / 64> words{};
    static std::uint64_t Mix(std::uintptr_t key) noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(key) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
        h *= 0xBF58476D1CE4E5B9ull;
        return h ^ (h >> 32);
    }
    void Clear() noexcept { words.fill(0); }
    void Add(std::uintptr_t key) noexcept {
        const auto h = Mix(key);
        const auto a = static_cast<std::uint32_t>(h) & (bits - 1), b = static_cast<std::uint32_t>(h >> 13) & (bits - 1);
        words[a >> 6] |= std::uint64_t{1} << (a & 63);
        words[b >> 6] |= std::uint64_t{1} << (b & 63);
    }
    bool MayContain(std::uintptr_t key) const noexcept {
        const auto h = Mix(key);
        const auto a = static_cast<std::uint32_t>(h) & (bits - 1), b = static_cast<std::uint32_t>(h >> 13) & (bits - 1);
        return ((words[a >> 6] >> (a & 63)) & (words[b >> 6] >> (b & 63)) & 1u) != 0;
    }
};
// The keys of a BSTScatterTable (the engine's hash set and map): `capacity` slots of `stride` bytes at `entries`, the key at +0
// and the chain's next pointer at +next (0 in a free slot, else another slot or the end marker `sentinel`). Every occupied
// slot's key goes into the filter; false when a next pointer is none of those (another layout, or a table changing under us).
inline bool AddTableKeys(KeyFilter& filter, const std::byte* entries, std::uint32_t capacity, std::uintptr_t sentinel,
                         std::size_t stride, std::size_t next) noexcept {
    const auto first = reinterpret_cast<std::uintptr_t>(entries);
    const auto end = first + static_cast<std::uintptr_t>(capacity) * stride;
    for (std::uint32_t slot = 0; slot < capacity; ++slot) {
        const std::byte* const entry = entries + static_cast<std::size_t>(slot) * stride;
        std::uintptr_t link{}, key{};
        std::memcpy(&link, entry + next, sizeof(link));
        if (!link) continue;
        if (link != sentinel && (link < first || link >= end || (link - first) % stride)) return false;
        std::memcpy(&key, entry, sizeof(key));
        filter.Add(key);
    }
    return true;
}
// VisibleList: DoQuery appends, for every set object bit i from `start` up to `count`, the index i to an Umbra::IndexList
// ({int* data; int capacity; int size}, getSize = min(capacity, size)) with getSize, setSize(size + 1), getSize, getPtr. With
// room for every bit (start >= 0, 0 <= size, count - start <= capacity - size) that is data[size++] = i in ascending order,
// which this does a 32-bit word at a time. Returns the new size.
inline std::int32_t AppendSetBits(const std::uint32_t* bits, std::int32_t start, std::int32_t count, std::int32_t* out,
                                  std::int32_t size) noexcept {
    if (start < 0 || count <= start) return size;
    const auto last = static_cast<std::uint32_t>(count - 1) >> 5;
    for (auto word = static_cast<std::uint32_t>(start) >> 5; word <= last; ++word) {
        std::uint32_t value = bits[word];
        if (word == static_cast<std::uint32_t>(start) >> 5) value &= ~0u << (static_cast<std::uint32_t>(start) & 31u);
        if (word == last && (count & 31)) value &= (1u << (static_cast<std::uint32_t>(count) & 31u)) - 1u;
        while (value) {
            out[size++] = static_cast<std::int32_t>(word * 32u + static_cast<std::uint32_t>(std::countr_zero(value)));
            value &= value - 1u;
        }
    }
    return size;
}
// LampSlices (2026-11-11; design scratchpad lampslices\design.txt): a reused lamp's light pass samples its copy through a view of
// our own instead of the copy going back into the sun's depth array. BSGraphics::RenderTargetManager::SetTextureDepth (OG
// 0x1D31FF0) takes a depth target id to its shader view, view = column[idMap[id]] (RendererData::depthStencilTargets, 0x98 bytes
// each, srViewDepth at +0x88), and stores it for the calling thread's BSGraphics context (its TLS block +0xB20, else
// pDefaultContext; +0x1B70 +0x3E0 + slot*8), which binds it at the next draw. The addresses come from its rel32 operands, so a
// port needs no new constants.
inline constexpr std::size_t depthTargetStride = 0x98, depthTargetView = 0x88, depthTargetCount = 13;
inline constexpr std::size_t contextTls = 0xB20, contextState = 0x1B70, statePixelViews = 0x3E0;
inline constexpr std::string_view setTextureDepthPattern =
    "4963c04c8d0d????????4c638481????????8b0d????????65488b0425580000004d69c0980000004f8b0c08488b04c841b8200b0000498b04004885c07507"
    "488b05????????4805701b0000448bc24e398cc0e00300007435";
struct DepthViewSite { std::uint32_t views{}, idMap{}, tlsIndex{}, defaultContext{}; };  // RVAs, but idMap: an offset in the manager
inline std::int32_t Rel32(const std::uint8_t* code, std::size_t at) noexcept {
    std::int32_t value{};
    std::memcpy(&value, code+at, sizeof(value));
    return value;
}
// `code` holds PatternBytes(setTextureDepthPattern) bytes of the function at `rva`; false when they differ.
inline bool ParseSetTextureDepth(const std::uint8_t* code, std::uint32_t rva, DepthViewSite& site) noexcept {
    if (!MatchesPattern(code, setTextureDepthPattern)) return false;
    site.views = rva+0x0A+static_cast<std::uint32_t>(Rel32(code, 0x06));           // lea r9, [views]
    site.idMap = static_cast<std::uint32_t>(Rel32(code, 0x0E));                     // movsxd r8, [rcx+rax*4+idMap]
    site.tlsIndex = rva+0x18+static_cast<std::uint32_t>(Rel32(code, 0x14));         // mov ecx, [_tls_index]
    site.defaultContext = rva+0x46+static_cast<std::uint32_t>(Rel32(code, 0x42));   // mov rax, [pDefaultContext]
    return site.idMap < 0x10000;
}
// IsolateWorkerPrevis (ShadowHooks.cpp previsiso, 2026-11-18): BSPreCulledObjects::QEnabled, the same 33 bytes on every desktop build
// (cmp byte [want], 0; jz; cmp byte [ini], 0; jz; cmp byte [temp], 0; jnz; mov al, 1; ret; xor al, al; ret), and SetTempDisabled at
// QEnabled + 0x80 (cmp byte [want], 0; mov byte [temp], cl). The three bytes as RVAs; false when either function differs or
// SetTempDisabled writes another byte than the third one QEnabled reads (bTempDisabled, bWantEnabled + 1).
inline constexpr std::string_view previsQueryPattern = "803d????????007415803d????????00740c803d????????007503b001c332c0c3";
inline constexpr std::string_view previsSetTempPattern = "803d????????00880d????????";
inline constexpr std::uint32_t previsSetTempOffset = 0x80;
struct PrevisSwitch { std::uint32_t want{}, ini{}, temp{}; };
inline bool ParsePrevisSwitch(const std::uint8_t* query, const std::uint8_t* setTemp, std::uint32_t rva, PrevisSwitch& out) noexcept {
    if (!MatchesPattern(query, previsQueryPattern) || !MatchesPattern(setTemp, previsSetTempPattern)) return false;
    const auto at = [](std::uint32_t from, const std::uint8_t* code, std::size_t operand, std::uint32_t end) {
        return from+end+static_cast<std::uint32_t>(Rel32(code, operand));
    };
    out = {at(rva, query, 2, 7), at(rva, query, 11, 16), at(rva, query, 20, 25)};
    const auto set = rva+previsSetTempOffset;
    return out.temp == out.want+1 && at(set, setTemp, 2, 7) == out.want && at(set, setTemp, 9, 13) == out.temp;
}
// NG 1.10.984 and the 1.11 builds compile SetTextureDepth with the same operands in another order (1.11.221 0x1839FD0, Ghidra
// Combined q1001 2026-11-12): movsxd rax, r8d; lea r9, [views]; mov r8d, 0xB20; movsxd rcx, [rcx+rax*4+idMap]; imul rax, rcx, 0x98;
// mov ecx, [_tls_index]; ...; mov rcx, [pDefaultContext]; add rcx, 0x1B70; mov r8d, edx; cmp [rcx+r8*8+0x3E0], r9. The same table
// stride, TLS field and context offsets as 1.10.163's.
inline constexpr std::string_view setTextureDepthLaterPattern =
    "4963c04c8d0d????????41b8200b000048638c81????????4869c1980000008b0d????????4e8b0c0865488b042558000000488b04c8498b0c004885c97507"
    "488b0d????????4881c1701b0000448bc24e398cc1e00300007438";
inline bool ParseSetTextureDepthLater(const std::uint8_t* code, std::uint32_t rva, DepthViewSite& site) noexcept {
    if (!MatchesPattern(code, setTextureDepthLaterPattern)) return false;
    site.views = rva+0x0A+static_cast<std::uint32_t>(Rel32(code, 0x06));           // lea r9, [views]
    site.idMap = static_cast<std::uint32_t>(Rel32(code, 0x14));                     // movsxd rcx, [rcx+rax*4+idMap]
    site.tlsIndex = rva+0x25+static_cast<std::uint32_t>(Rel32(code, 0x21));         // mov ecx, [_tls_index]
    site.defaultContext = rva+0x46+static_cast<std::uint32_t>(Rel32(code, 0x42));   // mov rcx, [pDefaultContext]
    return site.idMap < 0x10000;
}
// BSDFLightShader::SetupGeometry's lamp shadow binds (OG 0x28C2E9C): lea r15, [gRenderTargetManager]; mov edx, 4; mov rcx, r15; ...;
// call SetTextureDepth (t4); mov r8d, ebx; mov edx, 5; mov rcx, r15; call SetTextureDepth (t5). The manager and both call targets.
inline constexpr std::string_view lampBindPattern =
    "4c8d3d????????ba04000000498bcff3490f2ac0448bc3f30f5ec8f3410f114a08e8????????448bc3ba05000000498bcfe8????????";
struct LampBindSite { std::uint32_t manager{}, firstCall{}, secondCall{}; };
inline bool ParseLampBinds(const std::uint8_t* code, std::uint32_t rva, LampBindSite& site) noexcept {
    if (!MatchesPattern(code, lampBindPattern)) return false;
    site.manager = rva+0x07+static_cast<std::uint32_t>(Rel32(code, 0x03));
    site.firstCall = rva+0x26+static_cast<std::uint32_t>(Rel32(code, 0x22));
    site.secondCall = rva+0x36+static_cast<std::uint32_t>(Rel32(code, 0x32));
    return true;
}
// Why a reused lamp keeps the put-back (LightPutBack) instead of having its light pass sample its copy, first reason first.
// View: the copy's view could not be made (decided after the others).
enum class SliceRefusal : std::uint8_t { None, Volumetric, Godray, Geometry, Slices, Array, View, Count };
struct LampSliceFacts {
    bool volumetric{};  // light +0x1D4: ImageSpaceEffectVLSLight reads the shared array after the light pass
    bool godray{};      // light +0x1DC: so do the godrays, between the Render and the light pass
    bool geometry{};    // light +0x148, the light's volume: without it no light pass comes (and the self-check would count a miss)
    bool array{};       // the shared array the light pass binds is the copy's source, alike but for its slice count
    std::uint32_t maps{}, lightMaps{};  // the copy's and the light's map counts
    std::array<std::uint32_t, 2> slices{};  // each map's slice in the shared array (+0x54)
};
inline SliceRefusal LampSliceRefusal(const LampSliceFacts& facts) noexcept {
    if (facts.volumetric) return SliceRefusal::Volumetric;
    if (facts.godray) return SliceRefusal::Godray;
    if (!facts.geometry) return SliceRefusal::Geometry;
    // The stock light shaders sample slice 0 (spot) or slices 0 and 1 (omni) whatever the maps' slice fields say, and the copy
    // holds map i in slice i: the lamp's maps must sit at their own index in the shared array.
    if (!facts.maps || facts.maps > facts.slices.size() || facts.maps != facts.lightMaps) return SliceRefusal::Slices;
    for (std::uint32_t i = 0; i < facts.maps; ++i)
        if (facts.slices[i] != i) return SliceRefusal::Slices;
    if (!facts.array) return SliceRefusal::Array;
    return SliceRefusal::None;
}
// The lamp whose light pass samples its copy, from its Render until the next lamp begins; Swapped counts the light-pass binds that
// took the copy's view. Bind, Swapped and Finish on the lamp loop's thread; Forget (its copy going) from whichever thread holds the
// cache's lock. Finish says Missed when a bound lamp's light pass never took the view: it was lit with the shared slices.
struct SliceBinding {
    enum class End : std::uint8_t { Idle, Swapped, Missed };
    std::atomic<const void*> light{nullptr};
    std::atomic<std::uint32_t> swaps{0};
    void Bind(const void* lamp) noexcept {
        swaps.store(0, std::memory_order_relaxed);
        light.store(lamp, std::memory_order_release);
    }
    bool Holds(const void* lamp) const noexcept { return lamp && light.load(std::memory_order_acquire) == lamp; }
    void Swapped() noexcept { swaps.fetch_add(1, std::memory_order_relaxed); }
    End Finish() noexcept {
        if (!light.exchange(nullptr, std::memory_order_acq_rel)) return End::Idle;
        return swaps.load(std::memory_order_relaxed) ? End::Swapped : End::Missed;
    }
    void Forget() noexcept { light.store(nullptr, std::memory_order_release); }
};
// SerialSmall (Starfield 1.16 runs work under 300 items serially): a split pays only when its work outweighs the extra jobs'
// wake-ups and merges. umbra8 measures the query's job time (summed over its jobs, microseconds) and keeps an average over about
// the last 8 queries; the first measurement sets it (at least 1, so 0 means "none yet").
inline std::uint32_t AverageCost(std::uint32_t average, std::uint64_t cost) noexcept {
    const auto sample = static_cast<std::int64_t>(std::min<std::uint64_t>(cost, 0x7FFFFFFFu));
    if (!average) return static_cast<std::uint32_t>(std::max<std::int64_t>(sample, 1));
    const auto next = static_cast<std::int64_t>(average) + (sample - static_cast<std::int64_t>(average)) / 8;
    return static_cast<std::uint32_t>(std::max<std::int64_t>(next, 1));
}
// A query splits once the average reaches the minimum and stays split until it falls a quarter below it, so a scene near the line
// does not switch every frame (the split's own overhead also raises its measured time a little). No measurement yet: no split.
inline bool KeepSplit(bool splitting, std::uint32_t averageUs, std::uint32_t minimumUs) noexcept {
    if (!averageUs) return false;
    return splitting ? std::uint64_t{averageUs} * 4 >= std::uint64_t{minimumUs} * 3 : averageUs >= minimumUs;
}
// FarSkinned: whether cascade `cascade` of this frame's `count` leaves skinned casters out. `from` >= 0 is the first such cascade;
// below 0 the last one, but never the nearest (Low and Medium draw two cascades; a single cascade keeps everything).
inline bool SkinlessCascade(std::uint32_t cascade, std::uint32_t count, int from) noexcept {
    if (cascade >= count) return false;
    if (from >= 0) return cascade >= static_cast<std::uint32_t>(from);
    return count > 1 && cascade == count - 1;
}
// RainSlice (Fallout 76: bUseTimeSlicedRainOcclusion, iRainOcclusionUpdateFrameDelay). Precipitation::RenderOcclusionMapImpl stores
// XmOcclusionS = transpose(T(d) * VP), 16 floats row-major (DirectX::XMMatrixMultiplyTranspose): T(d) the translation by d = main
// camera position - occlusion camera position, VP the occlusion camera's camera-relative view-projection. For the same occlusion
// camera, a main camera moved by `delta` since then gives the same matrix but for entry 3 of each stored row, which grows by
// delta . (that row's first three entries).
inline void ShiftOcclusionMatrix(const float* rendered, float dx, float dy, float dz, float* out) noexcept {
    for (int row = 0; row < 4; ++row) {
        const float* m = rendered + row * 4;
        float* o = out + row * 4;
        o[0] = m[0];
        o[1] = m[1];
        o[2] = m[2];
        o[3] = m[3] + dx * m[0] + dy * m[1] + dz * m[2];
    }
}
// RainSlice: a map last rendered `framesSinceRender` frames ago renders again on this frame when that reaches the slice (a slice of
// 0 or 1 renders every frame).
inline bool RainSliceDue(std::uint32_t framesSinceRender, std::uint32_t slice) noexcept { return slice <= 1 || framesSinceRender + 1 >= slice; }
// FarNoAlpha (Fallout 76: iFirstShadowSplitWithoutAlphaTest): whether cascade `cascade` of `count` draws without alpha testing.
// `first` >= 0 is the first such cascade; below 0 the last one, but never a single cascade (as SkinlessCascade).
inline bool DropAlphaTest(std::uint32_t cascade, std::uint32_t count, int first) noexcept {
    if (cascade >= count) return false;
    if (first >= 0) return cascade >= static_cast<std::uint32_t>(first);
    return count > 1 && cascade == count - 1;
}
// LampMovers and CascadeCasters: a sorted set of 3D roots, and the first node of a parent chain (the node first, at most `hops`
// nodes) that is one of them. Node is anything with a `parent` pointer (RE::NiAVObject, or a test double).
struct RootSet {
    std::vector<const void*> roots;
    void Clear() noexcept { roots.clear(); }
    void Add(const void* root) { roots.push_back(root); }
    void Seal() {
        std::sort(roots.begin(), roots.end());
        roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    }
    bool Contains(const void* node) const noexcept { return std::binary_search(roots.begin(), roots.end(), node); }
    template <class Node> const Node* Find(const Node* node, int hops = 64) const noexcept {
        for (int hop = 0; node && hop < hops; ++hop, node = node->parent)
            if (Contains(node)) return node;
        return nullptr;
    }
    template <class Node> bool Under(const Node* node, int hops = 64) const noexcept { return Find(node, hops) != nullptr; }
};
// CascadeCasters: the box a cascade's walk clips with, as Umbra::CameraTransform::set takes a camera (depth range 0, the matrix as
// stored: rows x, y, z, w; a point is inside when -w <= x <= w, -w <= y <= w and 0 <= z <= w; Umbra::Transformer::init reads the near
// plane from row z and the far one from w - z). `planes` are NiFrustumPlanes' six (near, far, left, right, top, bottom), each
// {normal, constant} with normal . p - constant >= 0 inside, and `active` its plane mask (bit i: plane i clips): the planes
// BSShadowDirectionalLight::AccumulateFromLists clips a cascade's walk with (its map culler's custom planes, from UpdateCamerasI, when
// it has them). An inactive plane is placed `reach` world units beyond its active partner, so nothing on that side is cut; a pair
// must be parallel and opposite with room between them, and at least one of each pair active, else false (nothing written).
// `margin` widens the box on every side (world units). w = 1.
inline bool OrthoClipMatrix(const float (&planes)[6][4], std::uint32_t active, float margin, float reach, float (&out)[16]) noexcept {
    float rows[3][4]{};
    for (int pair = 0; pair < 3; ++pair) {
        bool useA = (active >> (pair * 2)) & 1u;
        const bool useB = (active >> (pair * 2 + 1)) & 1u;
        if (!useA && !useB) return false;
        const float* a = planes[pair * 2];
        const float* b = planes[pair * 2 + 1];
        const double la = std::sqrt(double(a[0]) * a[0] + double(a[1]) * a[1] + double(a[2]) * a[2]);
        const double lb = std::sqrt(double(b[0]) * b[0] + double(b[1]) * b[1] + double(b[2]) * b[2]);
        if ((useA && !(la > 1e-6 && std::isfinite(la))) || (useB && !(lb > 1e-6 && std::isfinite(lb)))) return false;
        // The first plane's direction n (from the second, reversed, when the first is inactive) and the box along it:
        // n . p from `low` to `high`.
        double n[3]{}, low = 0.0, high = 0.0;
        if (useA && useB) {
            const double dot = (double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2]) / (la * lb);
            // UpdateCamerasI copies the far plane over the near one when it opens the light's side (DisablePlane 0, SetPlane 0 =
            // plane 1): the same plane twice cuts one side only.
            const bool same = dot > 0.99999 && std::abs(a[3] / la - b[3] / lb) <= 1e-3 * (1.0 + std::abs(b[3] / lb));
            if (same) useA = false;
            else if (!(dot < -0.99999)) return false;
        }
        if (useA) {
            for (int k = 0; k < 3; ++k) n[k] = a[k] / la;
            low = a[3] / la;
        } else {
            for (int k = 0; k < 3; ++k) n[k] = -b[k] / lb;
        }
        if (useB) high = -(b[3] / lb);  // -n . p - cb >= 0
        if (!useA) low = high - reach;
        if (!useB) high = low + reach;
        low -= margin;
        high += margin;
        const double width = high - low;
        if (!(width > 1e-3) || !std::isfinite(width) || !std::isfinite(low)) return false;
        // s(p) = n . p - low runs from 0 to width across the box.
        const double scale = pair == 0 ? 1.0 / width : 2.0 / width, offset = pair == 0 ? 0.0 : -1.0;
        const int row = pair == 0 ? 2 : pair - 1;  // near/far: z; left/right: x; top/bottom: y
        for (int k = 0; k < 3; ++k) rows[row][k] = static_cast<float>(n[k] * scale);
        rows[row][3] = static_cast<float>(-low * scale + offset);
    }
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 4; ++k) out[r * 4 + k] = rows[r][k];
    out[12] = 0.0f;
    out[13] = 0.0f;
    out[14] = 0.0f;
    out[15] = 1.0f;
    return true;
}
// Whether a point is inside NiFrustumPlanes' active planes, `slack` world units outside each allowed.
inline bool InsidePlanes(const float (&planes)[6][4], std::uint32_t active, float x, float y, float z, float slack) noexcept {
    for (int i = 0; i < 6; ++i) {
        if (!((active >> i) & 1u)) continue;
        const double length = std::sqrt(double(planes[i][0]) * planes[i][0] + double(planes[i][1]) * planes[i][1] +
                                        double(planes[i][2]) * planes[i][2]);
        if (!(length > 1e-6)) return false;
        if ((planes[i][0] * double(x) + planes[i][1] * double(y) + planes[i][2] * double(z) - planes[i][3]) / length < -slack) return false;
    }
    return true;
}
// Whether a point lies inside such a matrix's box (the test Umbra's frustum makes of it), with `slack` in clip units.
inline bool InsideClip(const float (&m)[16], float x, float y, float z, float slack = 0.0f) noexcept {
    const float cx = m[0] * x + m[1] * y + m[2] * z + m[3], cy = m[4] * x + m[5] * y + m[6] * z + m[7];
    const float cz = m[8] * x + m[9] * y + m[10] * z + m[11], cw = m[12] * x + m[13] * y + m[14] * z + m[15];
    return cx >= -cw - slack && cx <= cw + slack && cy >= -cw - slack && cy <= cw + slack && cz >= -slack && cz <= cw + slack;
}
// CascadeCasters: one job's masked query (its casters' Umbra indices and, at the same positions, their cascade bits) merged into
// `maskOf` (one byte per Umbra object); false when the two lists do not pair up (then none of the query's masks is trusted).
inline bool MergeCascadeMasks(const std::int32_t* indices, std::int32_t indexCount, const std::int32_t* masks, std::int32_t maskCount,
                              std::uint8_t* maskOf, std::int32_t objects) noexcept {
    if (indexCount != maskCount || indexCount < 0 || indexCount > objects || (indexCount && (!indices || !masks))) return false;
    for (std::int32_t i = 0; i < indexCount; ++i) {
        if (indices[i] < 0 || indices[i] >= objects) return false;
        maskOf[indices[i]] |= static_cast<std::uint8_t>(masks[i]);
    }
    return true;
}
// Parallel sun cull (ShadowHooks.cpp psc, the lab's FPS_BENCH_PARALLEL_CASCADES=2): the engine's BSCuller and the arenas that hold
// them (Ghidra Combined, OG by PDB names; the same offsets on NG 1.10.984 and AE 1.11.240). A culler is one arena element of 0x3A70
// bytes with the next page's address right after it: planes +0x00, bounds +0x60 in blocks of four entries (x, y, z, radius rows),
// objects +0x2060, 5-byte records +0x3060 ([0] the frustum verdict BSCullingGroup::Process writes, [1] always visible, [2..4] alpha
// groups), count +0x3A68 (at most 0x200).
namespace culler {
inline constexpr std::size_t bytes = 0x3A70, entries = 0x200, bounds = 0x60, objects = 0x2060, records = 0x3060, count = 0x3A68;
inline std::uint32_t Count(const std::byte* element) noexcept {
    std::uint32_t value;
    std::memcpy(&value, element + count, sizeof(value));
    return value;
}
}  // namespace culler
// The engine's walk over a BSTObjectArena<BSCuller, ..., 1> (BSCullingGroup::Process, SetClipPlanes, AccumulatePassesFromArena):
// +0x00 the first page, +0x10 the last, +0x20 the end, +0x28 the first element; equal ends: empty. Appends the elements in that
// order; false when the arena does not read as that, or holds more than `limit` elements.
inline bool ArenaElements(const std::byte* arena, std::size_t limit, std::vector<const std::byte*>& out) {
    const auto field = [](const void* at, std::size_t offset) {
        std::uintptr_t value;
        std::memcpy(&value, static_cast<const std::byte*>(at) + offset, sizeof(value));
        return value;
    };
    const auto first = field(arena, 0x28), last = field(arena, 0x20);
    if (first == last) return true;
    auto page = field(arena, 0x00);
    if (!page || !first) return false;
    auto end = last;
    if (const auto tail = field(arena, 0x10); tail && tail + culler::bytes <= end)
        if (const auto spare = field(reinterpret_cast<const void*>(tail), culler::bytes)) end = spare;
    for (auto cursor = first; cursor != end;) {
        const auto* element = reinterpret_cast<const std::byte*>(cursor);
        if (out.size() >= limit || culler::Count(element) > culler::entries) return false;
        out.push_back(element);
        cursor += culler::bytes;
        if (page + culler::bytes <= cursor) {
            page = field(reinterpret_cast<const void*>(page), culler::bytes);
            if (!page) return cursor == end;
            cursor = page;
        }
    }
    return true;
}
// The parallel sun cull's jobs: one per cascade, idle -> queued (the calling thread posts them) -> running (whoever claims it) ->
// done. A claim takes a queued job of [begin, end) with one compare-exchange, scanning from the front or, for the helper threads,
// from the back: the calling thread keeps the first cascades (it registers them first) and the helpers take the last. -1: none queued.
namespace job {
inline constexpr std::uint32_t idle = 0, queued = 1, running = 2, done = 3;
}  // namespace job
template <class StateOf>
int ClaimQueued(StateOf&& stateOf, int begin, int end, bool fromBack) noexcept {
    for (int k = 0; k < end - begin; ++k) {
        const int i = fromBack ? end - 1 - k : begin + k;
        std::atomic<std::uint32_t>& state = stateOf(i);
        std::uint32_t expected = job::queued;
        if (state.load(std::memory_order_acquire) == job::queued &&
            state.compare_exchange_strong(expected, job::running, std::memory_order_acq_rel))
            return i;
    }
    return -1;
}
// The self-check's comparisons of two cullers the same walk filled (the engine's group and a clone of it). Root cullers: entries
// whose verdict (record byte 0) differs. Children: entries whose object, bound or any record byte differs. A count that differs
// counts every entry of the larger (at least one).
inline std::uint32_t VerdictDifferences(const std::byte* a, const std::byte* b) noexcept {
    const auto na = culler::Count(a), nb = culler::Count(b);
    if (na != nb) return std::max<std::uint32_t>({na, nb, 1u});
    std::uint32_t differing = 0;
    for (std::uint32_t i = 0; i < na; ++i) differing += a[culler::records + i * 5] != b[culler::records + i * 5] ? 1u : 0u;
    return differing;
}
inline std::uint32_t EntryDifferences(const std::byte* a, const std::byte* b) noexcept {
    const auto na = culler::Count(a), nb = culler::Count(b);
    if (na != nb) return std::max<std::uint32_t>({na, nb, 1u});
    std::uint32_t differing = 0;
    for (std::uint32_t i = 0; i < na; ++i) {
        bool same = std::memcmp(a + culler::objects + i * 8, b + culler::objects + i * 8, 8) == 0 &&
                    std::memcmp(a + culler::records + i * 5, b + culler::records + i * 5, 5) == 0;
        const std::size_t lane = culler::bounds + ((i >> 2) * 16 + (i & 3)) * 4;
        for (std::size_t row = 0; row < 4 && same; ++row) same = std::memcmp(a + lane + row * 0x10, b + lane + row * 0x10, 4) == 0;
        differing += same ? 0u : 1u;
    }
    return differing;
}
}  // namespace fps::lab
