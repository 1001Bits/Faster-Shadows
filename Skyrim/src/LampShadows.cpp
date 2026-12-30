// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "LampShadows.h"

#include "Compat.h"
#include "D3DTargets.h"
#include "FrameClock.h"
#include "Patch.h"
#include "Settings.h"
#include "SunCascades.h"

#include <Windows.h>

#include <format>
#include <unordered_map>
#include <vector>

// Lamp shadow reuse, after Faster Shadows for Fallout 4 (LampCache, SplitMovingCasters). Skyrim (Ghidra Combined, SE first):
// spot lamps (BSShadowFrustumLight) and omni lamps (BSShadowParabolicLight, two hemispheres) draw through RenderMap
// (100820/107604), which takes a free SHADOWMAPS slice from a bitmask whenever the descriptor's target is -1 (so a lamp's
// slice moves between frames), binds and clears it when the descriptor's bind flag (+0xE8) is set (an omni lamp's second
// hemisphere draws into the slice the first bound), draws the accumulator at +0x167 (99789/106436) and then computes the
// world-to-shadow matrix from the camera. Casters are left out at draw time (BSBatchRenderer::RenderPassImmediately), never at
// the cull: the cull also registers which geometry the lamp lights, and a lamp culled without its walls leaves them dark.
// A lamp whose light stands still keeps a copy of its static casters' map:
//   Wait   draws in full and copies the map aside;
//   Build  (the next frame, same camera) draws only its static casters and records them, copies that map as the lamp's
//          static copy, and puts the Wait frame's full map back for this frame;
//   Cached copies the static map into the cleared slice just before RenderMap's draw and draws only what is not in it
//          (characters, skinned, animated, effects, objects seen moving, objects new in its light) on top;
//   Hidden (its light wholly off screen) puts the static map in and draws nothing.
// Pinned slices: at RenderMap's SetDepthStencilRenderTarget call (100820 +0x12B / AE +0x12D) a lamp takes back the slice it
// had last frame when that slice is still free in the engine's free-slice mask (read at +0xBE / AE +0xC0). When that slice
// still holds this lamp's statics-only map from last frame (no other light drew into it since, nothing moving was drawn
// over it), the lamp keeps it as it is: no clear (target mode 3), no copy, only this frame's moving casters drawn on top.
// The static copy is rebuilt after StillRefreshFrames frames (above 60 FPS: as long as they last at 60 FPS), when a static
// caster moved (it is then treated as moving), or when the light moved. Copies are made with the render targets unbound
// and rebound afterwards, and the slice is read from the bound depth view (src/D3DTargets.h).

namespace fss::lamps {
namespace {
using DrawFn = void (*)(void* camera, void* accumulator, std::uint32_t flags);
using PassFn = void (*)(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest, std::uint32_t flags);
using SetDepthFn = void (*)(void* manager, std::int32_t target, std::int32_t mode, std::uint32_t slice, bool readOnly);
using Texture = REX::W32::ID3D11Texture2D;

constexpr std::uint32_t lightCount = 0x140, lightDescriptors = 0x148, lightDescriptorSize = 0x158;
// The shadow light's descriptors and its BSLight fields, and RenderMap's sites: SE/AE, and Skyrim VR (Ghidra Combined).
struct LampLayout {
    std::uint32_t descriptorStride, descriptorCamera, descriptorTarget, descriptorSlice, descriptorBind;
    std::uint32_t bsLightNiLight, bsLightPosition;
    std::uint32_t renderMapDraw;
    std::array<std::pair<std::uint32_t, std::uint32_t>, 3> cameraRanges;
};
constexpr LampLayout flatLamps{0xF0, 0x40, 0x54, 0x58, 0xE8, 0x48, 0x50, 0x167, {{{0x48, 0xB0}, {0x110, 0x150}, {0x150, 0x188}}}};
// Skyrim VR 1.4.15: descriptor stride 0x108 (two cameras +0x40/+0x48, two accumulators +0x50/+0x58), target +0x64, slice +0x70,
// clear flag +0x100; a lamp's map is drawn by RenderMap's non-stereo call at +0x27C; the camera's frustum is read through
// its pointer at +0x180 (the third range below, 0x1C bytes from that pointer).
LampLayout vrLamps{0x108, 0x40, 0x64, 0x70, 0x100, 0x48, 0x50, 0x27C, {{{0x48, 0xB0}, {0x138, 0x178}, {0, 0x1C}}}};
const LampLayout* lampLayout = &flatLamps;
constexpr std::int32_t targetLampMaps = 4;  // RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS
constexpr std::size_t maxLamps = 12, maxCasters = 4096, maxSunCasters = 32768, maxDescriptors = 2, maxCacheBytes = 384ull << 20;
constexpr std::uint32_t volumetricPass = 0x100;  // RenderMap's flag for a sun cascade's volumetric-light map
constexpr std::uint32_t stableFrames = 3;
constexpr std::size_t cameraBytes = 0x100;  // room for either layout's camera state

template <class T>
T& At(void* base, std::uintptr_t offset) noexcept {
    return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(base) + offset);
}

enum class Mode : std::uint8_t { Full, Wait, Build, Cached, Hidden, Count };
constexpr const char* modeNames[] = {"full", "wait", "build", "cached", "hidden"};

struct Caster {
    RE::NiPointer<RE::NiAVObject> object;
    const void* parent{};
    std::array<std::uint8_t, sizeof(RE::NiTransform)> world{};
    bool hidden{};
};
// Flat open-addressing pointer set (identities only, never dereferenced): contiguous in cache and reuses its backing
// vector across static-copy rebuilds without per-node heap allocations.
class FlatPtrSet {
    std::vector<const void*> slots_;
    std::size_t count_{};

    static std::size_t Hash(const void* ptr) noexcept {
        auto h = reinterpret_cast<std::uintptr_t>(ptr);
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return static_cast<std::size_t>(h);
    }
    void Grow(std::size_t newCap) {
        std::vector<const void*> next(newCap, nullptr);
        const std::size_t mask = newCap - 1;
        for (const void* p : slots_) {
            if (!p) continue;
            std::size_t idx = Hash(p) & mask;
            while (next[idx]) idx = (idx + 1) & mask;
            next[idx] = p;
        }
        slots_.swap(next);
    }

public:
    bool contains(const void* ptr) const noexcept {
        if (!ptr || slots_.empty()) return false;
        const std::size_t mask = slots_.size() - 1;
        std::size_t idx = Hash(ptr) & mask;
        while (const void* cur = slots_[idx]) {
            if (cur == ptr) return true;
            idx = (idx + 1) & mask;
        }
        return false;
    }
    bool insert(const void* ptr) {
        if (!ptr) return false;
        if (slots_.empty()) Grow(64);
        else if ((count_ + 1) * 2 >= slots_.size()) Grow(slots_.size() * 2);
        const std::size_t mask = slots_.size() - 1;
        std::size_t idx = Hash(ptr) & mask;
        while (const void* cur = slots_[idx]) {
            if (cur == ptr) return false;
            idx = (idx + 1) & mask;
        }
        slots_[idx] = ptr;
        ++count_;
        return true;
    }
    void clear() noexcept {
        std::fill(slots_.begin(), slots_.end(), nullptr);
        count_ = 0;
    }
    void swap(FlatPtrSet& other) noexcept {
        slots_.swap(other.slots_);
        std::swap(count_, other.count_);
    }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
};
struct Lamp {
    void* light{};                 // the lamp, or a sun cascade's descriptor (the key of a sun cascade)
    void* sunLight{};              // a sun cascade: its light
    bool sun{};
    void* niLight{};
    std::uint32_t count{};
    std::array<void*, maxDescriptors> cameras{};
    std::array<std::array<std::uint8_t, cameraBytes>, maxDescriptors> cameraState{};
    Mode mode{Mode::Full};
    bool started{};                // this frame's first map was drawn through here
    bool splittable{};             // both hemispheres share one bound slice
    bool staticValid{}, waited{};  // the static copy matches; the shared Wait copy holds this lamp's full map
    std::chrono::steady_clock::time_point noRoomUntil{};  // retry building a static copy after this time
    bool intact{};                 // this frame kept last frame's statics-only slice as it was
    bool staticsOnly{};            // its slice holds its static map and nothing else
    std::uint32_t lastSlice{~0u};  // the slice it drew last, and that draw's serial
    std::uint64_t lastSerial{};
    std::uint32_t passesDrawn{};   // casters drawn into its map this frame
    std::vector<Caster> statics, recording;
    FlatPtrSet staticSet, recordingSet, movers;  // identities only, never dereferenced
    std::uint32_t drawn{};
    std::uint32_t stable{}, framesSince{};
    std::chrono::steady_clock::time_point builtAt{}, seen{};
    Texture* cache{};
    REX::W32::D3D11_TEXTURE2D_DESC cacheDesc{};
    Texture* frameTexture{};  // this frame's slice, as bound for the draw (the engine's texture)
    std::uint64_t sharedUntil{};  // shared its slice with another lamp in one frame: drawn as the game does until this frame
    std::uint32_t frameSubresource{};
};
struct DrawContext {
    Lamp* lamp{};
    int descriptor{-1};
    std::uint8_t* data{};
    bool allocating{};  // RenderMap takes a slice from the free mask in this call (the target was -1)
};
constexpr std::size_t maxSlices = 32;
std::array<std::pair<void*, std::uint64_t>, maxSlices> sliceWriter{};  // who drew each SHADOWMAPS slice last
struct SliceUse {
    void* light{};
    void* texture{};
    std::uint64_t frame{};
};
std::array<SliceUse, 64> sliceUse{};  // which lamp drew each subresource of the bound array, and in which frame
std::uint64_t sliceSerial = 0;
std::uint32_t* freeSlices = nullptr;  // the engine's free-slice mask
SetDepthFn originalSetDepth = nullptr;

std::mutex lock;
// Never destroyed: the casters hold references to the game's geometry, which must not be released after the game shut down.
auto& lamps = *new std::array<Lamp, maxLamps>();
thread_local DrawContext drawing{};
thread_local bool viaSite = false;  // inside one of the batch renderer's two pass-draw calls (decided there)
Texture* waitCopy = nullptr;  // the full map of the lamp that waits (one at a time)
REX::W32::D3D11_TEXTURE2D_DESC waitDesc{};
Lamp* waitOwner = nullptr;
std::size_t cacheBytes = 0;
std::uintptr_t frustumVtable = 0, parabolicVtable = 0;
bool cullHooked = false;
std::atomic<bool> skipCull{false};
DrawFn originalDraw = nullptr;
PassFn originalPass = nullptr;
std::array<PassFn, 2> originalSite{};
bool installed = false;
std::atomic<bool> live{true};  // the menu's lamp reuse switch
std::atomic<bool> sunCacheLive{true};  // [Lab] ToggleSunCache
std::atomic<bool> resetRequested{false};

struct Counters {
    std::array<std::uint64_t, static_cast<std::size_t>(Mode::Count)> modes{}, sunModes{};
    std::uint64_t sunTicks{}, sunMaps{};
    std::uint64_t moved{}, due{}, copyFailed{}, skippedPasses{}, drawnPasses{}, otherPath{}, pinned{}, intact{}, copies{}, autoFull{}, reassigned{}, shared{};
    std::uint64_t fullNew{}, fullUnstable{}, fullMovedMaps{}, fullOff{}, fullUnsplit{}, fullNoRoom{}, fullShared{}, fullWaitBusy{};  // full maps: a new or changed light, its camera not settled yet
    std::array<std::uint64_t, 3> fullMoved{};  // full maps from a moved camera, by the camera range that changed
    std::uint64_t drawTicks{};
    std::uint64_t intactTicks{}, intactMaps{}, otherTicks{}, otherMaps{};  // RenderMap CPU time of slices kept as they were / the rest
    // Diagnostics: RenderMap CPU time by the lamp's mode, the lamps' culls (Accumulate) by the mode the lamp drew in last, the copies.
    std::array<std::uint64_t, static_cast<std::size_t>(Mode::Count)> modeTicks{}, modeMaps{}, cullTicks{}, culls{};
    std::uint64_t cullOtherTicks{}, cullsOther{}, copyTicks{}, copyCount{}, cullsSkipped{};
} counters;
// Sun cascade caster draws that instanced drawing could merge (diagnostics, see Count).
struct Census {
    std::uint64_t maps{}, passes{}, eligible{}, repeats{}, groups{};
} census;
std::chrono::steady_clock::time_point nextReport{};

// Reuse=2: the game's frame time decides, separately for the lamps and for the sun cascades' static copies, one test at a
// time. Frames where the tested feature drew alternate, in blocks of 24, between using its copies and drawing in full,
// until each way has 400 counted frames (a block's first 6 are left out: the graphics card runs a few frames behind; a
// frame over twice its way's running mean is a hitch and left out). The copies then stay on for 30 s if their frames came
// out no slower (the sun cascades' copies: at least half a percent faster), else that feature draws in full until its
// next test. Copies cost graphics-card time that leaving casters out does not always repay where the card sets the pace;
// this keeps them only where they pay in frames.
constexpr std::uint32_t tagLampFull = 1, tagLampReuse = 2, tagSunFull = 4, tagSunReuse = 8;
constexpr std::uint32_t blockFrames = 24, settleFrames = 6, testFrames = 400;
constexpr auto holdTime = 30s, testLimit = 20s;
struct Choice {
    const char* name;
    std::uint32_t tagFull, tagReuse;
    double margin;  // the copies' frames must be at least this much faster (a fraction) to stay on
    bool testing{false}, reuse{true}, blockReuse{true};
    std::uint32_t block{};
    std::array<double, 2> sum{};
    std::array<std::uint32_t, 2> counted{};
    std::chrono::steady_clock::time_point until{}, started{};
    std::uint32_t tests{}, keptReuse{}, keptFull{}, hitches{}, abandoned{};
    double lastReuseMs{}, lastFullMs{};
};
Choice lampChoice{"Lamps", tagLampFull, tagLampReuse, 0.01};  // reuse must win by 1%: a tie or a frame cap draws in full
Choice sunChoice{"Sun cascade copies", tagSunFull, tagSunReuse, 0.005};

// Reuse=1: while the processor waits in Present for more than 15% of the frame (the graphics card sets the pace), the lamps
// draw in full, as the copies cost the card more than leaving casters out saves it; below 10% they use their copies again.
bool gpuRest = false;
void UpdateRest() noexcept {
    const auto& s = GetSettings();
    if (s.lampAuto || s.lampAlways) return;
    if (const double wait = frames::WaitShare(); wait >= 0.0) gpuRest = gpuRest ? wait > 0.10 : wait > 0.15;
}
bool ReuseNow(const Choice& c) noexcept {
    const auto& s = GetSettings();
    if (s.lampAuto) return c.testing ? c.blockReuse : c.reuse;
    return s.lampAlways || &c != &lampChoice || !gpuRest;
}
bool ReuseNow() noexcept { return ReuseNow(lampChoice); }

void StartTest(Choice& c, std::chrono::steady_clock::time_point now) {
    c.testing = true;
    c.started = now;
    c.block = 0;
    c.blockReuse = !c.blockReuse;
    c.sum = {};
    c.counted = {};
}

std::int64_t Ticks() noexcept {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}
double TickMs(std::uint64_t ticks) noexcept {
    static const double perMs = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000.0;
    }();
    return static_cast<double>(ticks) / perMs;
}

// Another mod that manages the lamps' shadow maps itself: Open Shaders' shadow caster manager (2.23) replaces the omni
// lamps' render (BSShadowParabolicLight vfunc 0xA), rewrites their slot index in RenderMap and caches their static casters
// itself. Two caches must never own the same lamp. Checked once, at the first lamp map, when every plugin has installed
// its hooks. SPS replaces the same function only to time it and calls the game's (InstancingAnalysis.cpp
// LightShadowRender); its AE lamp cache is checked on its own (compat::SpsLampCache).
enum class Owner : std::uint8_t { Unknown, Us, Foreign };
std::atomic<Owner> owner{Owner::Unknown};
bool LampsAreOurs() {
    const auto known = owner.load(std::memory_order_relaxed);
    if (known != Owner::Unknown) return known == Owner::Us;
    const auto render = *reinterpret_cast<const std::uintptr_t*>(parabolicVtable + 0xA * sizeof(std::uintptr_t));
    const auto module = patch::ModuleOf(render);
    if (_stricmp(module.c_str(), "SPS.dll") == 0) {
        owner.store(Owner::Us);
        logger::info("Lamp shadows: SPS.dll times the lamps' shadow map render and calls the game's; lamp shadow reuse stays on");
        return true;
    }
    // CSX 3.21.0 (FrameAnnotations.cpp BSShadowParabolicLight_RenderShadowmaps) wraps the same render in its paraboloid clip
    // fix, carried-light flag and shadow-culling scopes. Its lamps are drawn as the game does, without reuse.
    if (compat::Csx()) {
        owner.store(Owner::Foreign);
        logger::info("Lamp shadow reuse off: Community Shaders Expanded is loaded, so the lamps' shadow maps are drawn as the game does");
        return false;
    }
    if (module != patch::ModuleOf(REL::Module::get().base())) {
        owner.store(Owner::Foreign);
        logger::info("Lamp shadow reuse off: {} draws the lamps' shadow maps itself (its own lamp shadow manager), so the lamps are "
                     "left to it",
                     module);
        return false;
    }
    owner.store(Owner::Us);
    return true;
}

bool IsLamp(void* light) noexcept {
    if (!light) return false;
    const auto vtable = *static_cast<std::uintptr_t*>(light);
    return vtable == frustumVtable || vtable == parabolicVtable;
}
std::uint32_t DescriptorCount(void* light) noexcept {
    return std::min({At<std::uint32_t>(light, lightCount), At<std::uint32_t>(light, lightDescriptorSize), static_cast<std::uint32_t>(maxDescriptors)});
}
std::uint8_t* Descriptor(void* light, std::uint32_t i) noexcept { return At<std::uint8_t*>(light, lightDescriptors) + i * lampLayout->descriptorStride; }
int IndexOf(void* light, const std::uint8_t* descriptor) noexcept {
    const auto* data = At<std::uint8_t*>(light, lightDescriptors);
    if (!data || descriptor < data) return -1;
    const auto offset = static_cast<std::size_t>(descriptor - data);
    if (offset % lampLayout->descriptorStride) return -1;
    const auto i = offset / lampLayout->descriptorStride;
    return i < DescriptorCount(light) ? static_cast<int>(i) : -1;
}
void CameraBytes(void* camera, std::uint8_t* out) noexcept {
    std::size_t at = 0, range = 0;
    for (const auto& [begin, end] : lampLayout->cameraRanges) {
        const auto* source = static_cast<std::uint8_t*>(camera);
        if (lampLayout == &vrLamps && range == 2) source = At<std::uint8_t*>(camera, 0x180);  // VR: the frustum behind its pointer
        if (source) std::memcpy(out + at, source + begin, end - begin);
        at += end - begin;
        ++range;
    }
}
// The light's reach: the largest radius component, times its world scale when that is above 1. Never smaller than the radius.
float Radius(void* light) noexcept {
    auto* niLight = At<RE::NiLight*>(light, lampLayout->bsLightNiLight);
    if (!niLight) return 0.0f;
    const auto& radius = niLight->GetLightRuntimeData().radius;
    const float scale = niLight->world.scale;
    return std::max({radius.x, radius.y, radius.z}) * (std::isfinite(scale) && scale > 1.0f ? scale : 1.0f);
}
std::size_t BytesOf(const REX::W32::D3D11_TEXTURE2D_DESC& desc) noexcept {
    const auto format = static_cast<int>(desc.format);
    const std::size_t texel = format >= 53 && format <= 59 ? 2 : format >= 19 && format <= 22 ? 8 : 4;  // R16 family, R32G8X24 family
    return static_cast<std::size_t>(desc.width) * desc.height * texel;
}

void DropCache(Lamp& lamp) {
    if (lamp.cache) {
        lamp.cache->Release();
        cacheBytes -= std::min(cacheBytes, BytesOf(lamp.cacheDesc));
    }
    lamp.cache = nullptr;
    lamp.staticValid = false;
}
void Forget(Lamp& lamp) {
    DropCache(lamp);
    if (waitOwner == &lamp) waitOwner = nullptr;
    lamp = {};
}
Lamp* Find(void* light, bool create) {
    Lamp* free = nullptr;
    Lamp* oldest = nullptr;
    for (auto& lamp : lamps) {
        if (lamp.light == light) return &lamp;
        if (!lamp.light && !free) free = &lamp;
        if (!oldest || lamp.seen < oldest->seen) oldest = &lamp;
    }
    if (!create) return nullptr;
    Lamp* slot = free ? free : oldest;
    // A lamp seen this frame may be between its first and last map: never take its place (the game shadows at most four
    // lights at once, so this is only a safeguard).
    if (!free && std::chrono::steady_clock::now() - slot->seen < 100ms) return nullptr;
    Forget(*slot);
    slot->light = light;
    return slot;
}

// A harvested plant or a picked-up item is often hidden (app-culled) in place rather than moved or detached (idea from a
// review of Lamplighter; no code of it is used).
bool Hidden(const RE::NiAVObject* object, int levels = 8) {
    for (int depth = 0; object && depth < levels; ++depth, object = object->parent)
        if (object->GetAppCulled()) return true;
    return false;
}
// Static casters that moved, or were hidden or shown, since the static copy was drawn: they are moving casters from now on.
bool StaticsMoved(Lamp& lamp) {
    bool moved = false;
    // Statics are recorded in draw order, so neighbours mostly share a parent: its chain's hidden state is walked once per run.
    const RE::NiAVObject* lastParent = nullptr;
    bool lastParentHidden = false;
    const auto hidden = [&](const RE::NiAVObject* object) {
        if (object->GetAppCulled()) return true;
        const auto* parent = object->parent;
        if (parent != lastParent) {
            lastParent = parent;
            lastParentHidden = Hidden(parent, 7);  // the same eight levels as Hidden(object)
        }
        return lastParentHidden;
    };
    for (const auto& c : lamp.statics) {
        auto* object = c.object.get();
        if (!object || object->parent != c.parent || std::memcmp(&object->world, c.world.data(), c.world.size()) != 0 || hidden(object) != c.hidden) {
            if (object) lamp.movers.insert(object);
            moved = true;
        }
    }
    return moved;
}
// A lamp whose light cannot reach anything on screen. The NiLight's own world position (the BSLight's copy can lag a
// frame or sit elsewhere for attached lights), a margin, and never while the camera is inside the light's reach.
bool Offscreen(void* light) {
    auto* camera = RE::Main::WorldRootCamera();
    auto* niLight = At<RE::NiLight*>(light, lampLayout->bsLightNiLight);
    if (!camera || !niLight) return false;
    constexpr float margin = 128.0f;
    const auto radius = Radius(light);
    if (!(radius > 0.0f)) return false;
    const auto& at = niLight->world.translate;
    if (at.GetDistance(camera->world.translate) <= radius + margin) return false;
    const RE::NiBound bound{at, radius + margin};
    return !RE::NiCamera::BoundInFrustum(bound, camera);
}

Mode DecideStill(Lamp& lamp, bool still, void* light);

// Once per frame of the lamp, at its first map: this frame's mode.
Mode Decide(Lamp& lamp, void* light) {
    const auto now = std::chrono::steady_clock::now();
    lamp.seen = now;
    if (ReuseNow()) ++lamp.framesSince;  // frames drawn in full by the automatic choice do not age its copy: a test stays fair
    const auto count = DescriptorCount(light);
    void* niLight = At<void*>(light, lampLayout->bsLightNiLight);
    bool same = lamp.niLight == niLight && lamp.count == count && count > 0;
    for (std::uint32_t i = 0; same && i < count; ++i) same = lamp.cameras[i] == At<void*>(Descriptor(light, i), lampLayout->descriptorCamera);
    if (!same) {
        const auto light0 = lamp.light;
        Forget(lamp);
        lamp.light = light0;
        lamp.seen = now;
        lamp.niLight = niLight;
        lamp.count = count;
        for (std::uint32_t i = 0; i < count; ++i) lamp.cameras[i] = At<void*>(Descriptor(light, i), lampLayout->descriptorCamera);
        ++counters.fullNew;
        return Mode::Full;
    }
    // The light stood still since the last draw (cameras bit for bit as then)?
    std::array<std::uint8_t, cameraBytes> state{};
    bool still = true;
    for (std::uint32_t i = 0; still && i < count; ++i) {
        CameraBytes(lamp.cameras[i], state.data());
        still = state == lamp.cameraState[i];
        if (!still && GetSettings().diagnostics) {
            ++counters.fullMovedMaps;
            std::size_t at = 0;
            for (std::size_t r = 0; r < lampLayout->cameraRanges.size(); ++r) {
                const auto size = lampLayout->cameraRanges[r].second - lampLayout->cameraRanges[r].first;
                if (std::memcmp(state.data() + at, lamp.cameraState[i].data() + at, size) != 0) ++counters.fullMoved[r];
                at += size;
            }
        }
    }
    return DecideStill(lamp, still, light);
}

// A sun cascade's frame (a redraw: kept cascades never get here): its camera is fitted to the view every frame, so it stands
// still only while the view and the sun do.
Mode DecideSun(Lamp& lamp, void* light, std::uint8_t* descriptor) {
    const auto now = std::chrono::steady_clock::now();
    lamp.seen = now;
    if (ReuseNow(sunChoice)) ++lamp.framesSince;
    void* camera = At<void*>(descriptor, lampLayout->descriptorCamera);
    if (!lamp.sun || lamp.sunLight != light || lamp.count != 1 || lamp.cameras[0] != camera) {
        const auto key = lamp.light;
        Forget(lamp);
        lamp.light = key;
        lamp.seen = now;
        lamp.sun = true;
        lamp.sunLight = light;
        lamp.count = 1;
        lamp.cameras[0] = camera;
        return Mode::Full;
    }
    std::array<std::uint8_t, cameraBytes> state{};
    CameraBytes(camera, state.data());
    return DecideStill(lamp, state == lamp.cameraState[0], nullptr);
}

// The rest of a frame's mode, shared by lamps and sun cascades. light: the lamp, for the off-screen test (null: a sun cascade).
Mode DecideStill(Lamp& lamp, bool still, void* light) {
    const auto& s = GetSettings();
    const auto now = lamp.seen;
    const Choice& choice = light ? lampChoice : sunChoice;
    const bool noRoom = lamp.noRoomUntil.time_since_epoch().count() != 0 && now < lamp.noRoomUntil;
    if (!sun::LiveEnabled() || !live.load(std::memory_order_relaxed) || !s.lampReuse || !lamp.splittable || noRoom) {
        if (light) ++(!lamp.splittable ? counters.fullUnsplit : noRoom ? counters.fullNoRoom : counters.fullOff);
        return Mode::Full;
    }
    if (light && lamp.sharedUntil && lamp.sharedUntil > frames::Count()) {  // its slice was shared lately (as SPS does)
        ++counters.fullShared;
        return Mode::Full;
    }
    if (s.lampAuto) frames::Tag(ReuseNow(choice) ? choice.tagReuse : choice.tagFull);
    if (!still) {
        lamp.stable = 0;
        lamp.staticValid = false;
        lamp.waited = false;
        if (lamp.sun) {  // the view moves on through the world: hold no references to the scenery it leaves behind
            lamp.statics.clear();
            lamp.staticSet.clear();
            lamp.movers.clear();
        }
        return Mode::Full;
    }
    ++lamp.stable;
    if (!ReuseNow(choice)) {  // Auto: drawn in full, with no copies; its copy is kept for the next reuse frames
        ++counters.autoFull;
        return Mode::Full;
    }
    if (lamp.staticValid) {
        const auto frames = s.lampStillFrames;
        const bool aged = !s.lampRefreshByTime || now - lamp.builtAt >= std::chrono::microseconds(16667ull * frames);
        if (light && s.lampSkipOffscreen && (s.labLampForceHidden || Offscreen(light))) return Mode::Hidden;
        if (StaticsMoved(lamp)) {
            ++counters.moved;
            lamp.staticValid = false;
        } else if (lamp.framesSince >= 64 || (lamp.framesSince >= frames && aged)) {
            ++counters.due;
            lamp.staticValid = false;
            lamp.movers.clear();  // full interval without a static moving: purge stale mover addresses
        } else {
            return Mode::Cached;
        }
    }
    if (lamp.stable < stableFrames) {
        if (light) ++counters.fullUnstable;
        return Mode::Full;
    }
    if (waitOwner && waitOwner != &lamp && now - waitOwner->seen > 250ms) {  // it left the shadow lights between Wait and Build
        waitOwner->waited = false;
        waitOwner = nullptr;
    }
    if (waitOwner && waitOwner != &lamp) {  // another lamp is between its Wait and Build frames
        if (light) ++counters.fullWaitBusy;
        return Mode::Full;
    }
    if (lamp.waited && waitOwner == &lamp) return Mode::Build;
    return Mode::Wait;
}

void Report() {
    const auto& s = GetSettings();
    const auto now = std::chrono::steady_clock::now();
    if (!s.diagnostics || now < nextReport) return;
    if (nextReport.time_since_epoch().count()) {
        const auto& c = counters;
        std::string modes;
        for (std::size_t m = 0; m < c.modes.size(); ++m) modes += std::format("{}{} {}", m ? ", " : "", modeNames[m], c.modes[m]);
        logger::info("Lamps: {}; static copies refreshed: moved {} due {}; caster draws left out {}, drawn {} ({} by other paths); slices "
                     "taken back {}, reassigned (copy dropped) {}, shared a slice {}, kept as they were {}, copied in {}, copies failed {}; lamp map drawing {:.3f} ms per second; copies {} MB",
                     modes, c.moved, c.due, c.skippedPasses, c.drawnPasses, c.otherPath, c.pinned, c.reassigned, c.shared, c.intact, c.copies, c.copyFailed,
                     TickMs(c.drawTicks) / s.reportSeconds, cacheBytes >> 20);
        logger::info("Lamps drawn in full: new or changed light {}, camera moved {} (ranges {}/{}/{}), settling {}, reuse off {}, map not "
                     "splittable {}, no copy kept {}, slice shared {}, another lamp building {}",
                     c.fullNew, c.fullMovedMaps, c.fullMoved[0], c.fullMoved[1], c.fullMoved[2], c.fullUnstable, c.fullOff, c.fullUnsplit, c.fullNoRoom,
                     c.fullShared, c.fullWaitBusy);
        if (s.sunStaticCache) {
            std::string sunModes;
            for (std::size_t m = 0; m < c.sunModes.size(); ++m) sunModes += std::format("{}{} {}", m ? ", " : "", modeNames[m], c.sunModes[m]);
            logger::info("Sun cascade static copies: {}; {:.4f} ms CPU per redrawn map ({} maps)", sunModes,
                         c.sunMaps ? TickMs(c.sunTicks) / c.sunMaps : 0.0, c.sunMaps);
        }
        logger::info("Lamp maps, CPU per map: kept as they were {:.4f} ms ({} maps), others {:.4f} ms ({} maps)",
                     c.intactMaps ? TickMs(c.intactTicks) / c.intactMaps : 0.0, c.intactMaps, c.otherMaps ? TickMs(c.otherTicks) / c.otherMaps : 0.0,
                     c.otherMaps);
        if (cullHooked) {
            std::string byMode, cullsByMode;
            for (std::size_t m = 0; m < c.modeMaps.size(); ++m) {
                byMode += std::format("{}{} {:.4f} ms ({})", m ? ", " : "", modeNames[m], c.modeMaps[m] ? TickMs(c.modeTicks[m]) / c.modeMaps[m] : 0.0, c.modeMaps[m]);
                cullsByMode += std::format("{}{} {:.4f} ms ({})", m ? ", " : "", modeNames[m], c.culls[m] ? TickMs(c.cullTicks[m]) / c.culls[m] : 0.0, c.culls[m]);
            }
            std::uint64_t cullAll = c.cullOtherTicks, mapAll = 0;
            for (std::size_t m = 0; m < c.modeMaps.size(); ++m) cullAll += c.cullTicks[m], mapAll += c.modeTicks[m];
            logger::info("Lamp CPU: maps by mode {}; culls by the lamp's last mode {}, lamps not tracked {:.4f} ms ({}); copies {:.4f} ms ({}); "
                         "per second: culls {:.3f} ms, maps {:.3f} ms, copies {:.3f} ms; culls skipped (experiment) {}",
                         byMode, cullsByMode, c.cullsOther ? TickMs(c.cullOtherTicks) / c.cullsOther : 0.0, c.cullsOther,
                         c.copyCount ? TickMs(c.copyTicks) / c.copyCount : 0.0, c.copyCount, TickMs(cullAll) / s.reportSeconds,
                         TickMs(mapAll) / s.reportSeconds, TickMs(c.copyTicks) / s.reportSeconds, c.cullsSkipped);
        }
        if (frames::Installed()) {
            for (const Choice* a : {&lampChoice, &sunChoice}) {
                if (a == &sunChoice && !s.sunStaticCache) continue;
                logger::info("{}, automatic choice: {}; tests {} (copies kept {}, full drawing kept {}, abandoned {}); last test {:.3f} ms "
                             "per frame with copies, {:.3f} ms without; hitches left out {}",
                             a->name, a->testing ? "testing" : a->reuse ? "copies" : "full drawing", a->tests, a->keptReuse, a->keptFull,
                             a->abandoned, a->lastReuseMs, a->lastFullMs, a->hitches);
            }
            logger::info("Lamp maps drawn in full while the graphics card sets the pace or by the automatic choice {}; the game waits in Present {:.0f}% of the frame", c.autoFull,
                         100.0 * std::max(frames::WaitShare(), 0.0));
        }
    }
    counters = {};
    nextReport = now + std::chrono::seconds(s.reportSeconds);
}

void CheckReset() {
    if (!resetRequested.exchange(false)) return;
    for (auto& lamp : lamps) Forget(lamp);
    waitOwner = nullptr;
    if (GetSettings().lampAuto) {  // a new place: test again once the first seconds after loading have passed
        const auto now = std::chrono::steady_clock::now();
        for (Choice* c : {&lampChoice, &sunChoice}) {
            c->testing = false;
            c->reuse = true;
            c->until = now + (c == &lampChoice ? 5s : 8s);
        }
    }
}

REX::W32::ID3D11DeviceContext* GameContext() {
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    return renderer ? renderer->GetRuntimeData().context : nullptr;
}
bool Ensure(Texture*& texture, REX::W32::D3D11_TEXTURE2D_DESC& have, Texture* source, bool budgeted) {
    REX::W32::D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    desc.arraySize = 1;
    desc.mipLevels = 1;
    desc.miscFlags = 0;
    if (texture && std::memcmp(&have, &desc, sizeof(desc)) == 0) return true;
    if (texture) {
        texture->Release();
        texture = nullptr;
        if (budgeted) cacheBytes -= std::min(cacheBytes, BytesOf(have));
    }
    if (budgeted && cacheBytes + BytesOf(desc) > maxCacheBytes) return false;
    auto* context = GameContext();
    if (!context) return false;
    REX::W32::ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    if (!device) return false;
    const auto result = device->CreateTexture2D(&desc, nullptr, &texture);
    device->Release();
    if (result < 0 || !texture) {
        texture = nullptr;
        return false;
    }
    have = desc;
    if (budgeted) cacheBytes += BytesOf(desc);
    return true;
}

void Copy(Texture* destination, std::uint32_t destinationSubresource, Texture* source, std::uint32_t sourceSubresource) {
    const bool timed = GetSettings().diagnostics;
    const auto began = timed ? Ticks() : 0;
    d3d::CopyWhileUnbound(GameContext(), destination, destinationSubresource, source, sourceSubresource);
    if (timed) {
        counters.copyTicks += static_cast<std::uint64_t>(Ticks() - began);
        ++counters.copyCount;
    }
}

bool Moving(Lamp& lamp, RE::BSGeometry& geometry) {
    const auto& data = geometry.GetGeometryRuntimeData();
    if (data.skinInstance || geometry.GetType() == RE::BSGeometry::Type::kDynamicTriShape) return true;
    if (auto* property = data.shaderProperty.get()) {
        if (property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kTreeAnim) || netimmerse_cast<RE::BSEffectShaderProperty*>(property))
            return true;
    }
    return lamp.movers.contains(&geometry);
}
// True: this caster's draw into the lamp's map is left out (it is in the static copy, or this frame draws only statics).
bool SkipPass(Lamp& lamp, RE::BSGeometry* geometry) {
    switch (lamp.mode) {
    case Mode::Build:
        if (!geometry || Moving(lamp, *geometry)) return true;
        if (lamp.recording.size() < (lamp.sun ? maxSunCasters : maxCasters) && lamp.recordingSet.insert(geometry)) {
            Caster c;
            c.object.reset(geometry);
            c.parent = geometry->parent;
            std::memcpy(c.world.data(), &geometry->world, c.world.size());
            c.hidden = Hidden(geometry);
            lamp.recording.push_back(std::move(c));
        }
        return false;
    case Mode::Cached:
        return geometry && lamp.staticSet.contains(geometry);
    case Mode::Hidden:
        return true;
    default:
        return false;
    }
}
bool Skip(RE::BSRenderPass* pass) {
    auto* lamp = drawing.lamp;
    if (!lamp || !pass) return false;
    if (SkipPass(*lamp, pass->geometry)) {
        ++counters.skippedPasses;
        return true;
    }
    ++counters.drawnPasses;
    ++lamp->passesDrawn;
    return false;
}
// The batch renderer's two calls that draw shadow-map passes (as SPS's shadow cache filters them; Community Shaders' Interior
// Sun and SPS chain call hooks on the first). Chained: whatever the call held before is called on.
// Diagnostics: how many of a sun cascade map's caster draws repeat a mesh already drawn into the same map (same vertex
// and index buffers, vertex layout and technique, not alpha-tested, not skinned, not LOD or tree-animated): the draws
// that drawing instanced could merge (SPS's shadow instancing takes the same kind of draw).
struct CensusKey {
    const void* vertices;
    const void* indices;
    std::uint64_t layout;
    std::uint32_t technique;
    bool operator==(const CensusKey&) const = default;
};
struct CensusHash {
    std::size_t operator()(const CensusKey& k) const noexcept {
        return std::hash<const void*>{}(k.vertices) ^ (std::hash<const void*>{}(k.indices) << 1) ^ (std::hash<std::uint64_t>{}(k.layout) << 2) ^
               k.technique;
    }
};
thread_local int sunCascadeDraw = -1;
thread_local std::unordered_map<CensusKey, std::uint32_t, CensusHash> censusGroups;

void Count(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest) {
    ++census.passes;
    auto* geometry = pass ? pass->geometry : nullptr;
    if (!geometry || alphaTest) return;
    const auto& data = geometry->GetGeometryRuntimeData();
    if (data.skinInstance || geometry->GetType() != RE::BSGeometry::Type::kTriShape || !data.rendererData || !data.rendererData->vertexBuffer ||
        !data.rendererData->indexBuffer)
        return;
    using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
    if (auto* property = data.shaderProperty.get();
        property && property->flags.any(Flag::kLODLandscape, Flag::kLODObjects, Flag::kHDLODObjects, Flag::kTreeAnim))
        return;
    ++census.eligible;
    std::uint64_t layout = 0;
    std::memcpy(&layout, &data.vertexDesc, std::min(sizeof(layout), sizeof(data.vertexDesc)));
    const CensusKey key{data.rendererData->vertexBuffer, data.rendererData->indexBuffer, layout, technique};
    if (++censusGroups[key] == 1) ++census.groups;
    else ++census.repeats;
}

template <std::size_t Site>
void SiteThunk(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest, std::uint32_t flags) {
    if (Skip(pass)) return;
    if (sunCascadeDraw >= 0 && GetSettings().diagnostics) Count(pass, technique, alphaTest);
    if (originalPass) {
        const bool prev = viaSite;
        viaSite = true;
        originalSite[Site](pass, technique, alphaTest, flags);
        viaSite = prev;
    } else {
        originalSite[Site](pass, technique, alphaTest, flags);
    }
}
// The pass draw's entry, where it is still the game's code (SSE Engine Fixes detours it): passes of a lamp's map that came
// by another path than the two calls are decided here and counted.
void PassThunk(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest, std::uint32_t flags) {
    if (sun::Draining()) return;  // a waiting sun cascade binds no target: nothing of it may draw, whatever the path
    if (!viaSite && drawing.lamp && pass) {
        ++counters.otherPath;
        if (Skip(pass)) return;
    }
    originalPass(pass, technique, alphaTest, flags);
}

// RenderMap's draw of the accumulator, after it bound and cleared the slice: a Cached or Hidden lamp's static map goes in
// first, and the slice is noted for this frame's copies.
void DrawThunk(void* camera, void* accumulator, std::uint32_t flags) {
    if (auto* lamp = drawing.lamp; lamp && drawing.descriptor == 0) {
        std::scoped_lock guard(lock);
        std::uint32_t subresource = 0;
        lamp->frameTexture = d3d::CurrentDepthTarget(GameContext(), subresource);
        lamp->frameSubresource = subresource;
        // Two lamps drawn into one slice in the same frame (the engine shares or reuses slices): neither keeps a copy for a
        // while, and this one draws everything now (SPS refuses such lights for the same reason).
        if (const auto frame = frames::Count(); frame && lamp->frameTexture && !lamp->sun && subresource < sliceUse.size()) {
            auto& use = sliceUse[subresource];
            if (use.frame == frame && use.texture == lamp->frameTexture && use.light != lamp->light) {
                lamp->sharedUntil = frame + 120;
                if (auto* other = Find(use.light, false)) other->sharedUntil = frame + 120;
                lamp->staticValid = false;
                lamp->waited = false;
                if (lamp->mode != Mode::Full) lamp->mode = Mode::Full;
                ++counters.shared;
            }
            use = {lamp->light, lamp->frameTexture, frame};
        }
        if ((lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden) && !lamp->intact) {
            if (lamp->frameTexture && lamp->cache && lamp->staticValid) {
                Copy(lamp->frameTexture, subresource, lamp->cache, 0);
                ++counters.copies;
            } else {
                ++counters.copyFailed;
                lamp->mode = Mode::Full;  // this frame draws everything
                lamp->noRoomUntil = std::chrono::steady_clock::now() + 5s;
                lamp->statics.clear();
                lamp->staticSet.clear();
            }
        }
    }
    originalDraw(camera, accumulator, flags);
}

// One finished frame for one feature's test (lock held). other: the other feature, which must not be testing meanwhile.
void Feed(Choice& c, const Choice& other, std::uint32_t tag, double ms, std::chrono::steady_clock::time_point now) {
    if (!c.testing) {
        if (now >= c.until) {
            if (other.testing) c.until = now + 2s;  // one test at a time
            else StartTest(c, now);
        }
        return;
    }
    if (now - c.started > testLimit) {  // the feature stopped drawing (left the lamps, the view moved): keep the last choice
        ++c.abandoned;
        c.testing = false;
        c.until = now + holdTime;
        return;
    }
    const bool full = (tag & c.tagFull) != 0, reuse = (tag & c.tagReuse) != 0;
    if (full == reuse) return;  // the feature did not draw this frame
    const std::size_t way = reuse ? 1 : 0;
    if (c.block >= settleFrames && ms > 0.0 && ms < 100.0) {
        const double mean = c.counted[way] ? c.sum[way] / c.counted[way] : ms;
        if (c.counted[way] >= 16 && ms > 2.0 * mean) {
            ++c.hitches;
        } else {
            c.sum[way] += ms;
            ++c.counted[way];
        }
    }
    if (++c.block >= blockFrames) {
        c.block = 0;
        c.blockReuse = !c.blockReuse;
    }
    if (c.counted[0] < testFrames || c.counted[1] < testFrames) return;
    c.lastFullMs = c.sum[0] / c.counted[0];
    c.lastReuseMs = c.sum[1] / c.counted[1];
    c.reuse = c.lastReuseMs <= c.lastFullMs * (1.0 - c.margin);
    ++(c.reuse ? c.keptReuse : c.keptFull);
    ++c.tests;
    c.testing = false;
    c.until = now + holdTime;
}

// Each finished frame (render thread, from the game's Present): its tag says which way the lamps and the sun cascades
// were drawn.
void OnFrame(std::uint32_t tag, double ms) {
    std::scoped_lock guard(lock);
    const auto now = std::chrono::steady_clock::now();
    Feed(lampChoice, sunChoice, tag, ms, now);
    if (GetSettings().sunStaticCache) Feed(sunChoice, lampChoice, tag, ms, now);
}

// RenderMap binding its slice: a lamp takes back last frame's slice if it is free, and keeps it uncleared when it still
// holds the lamp's statics-only map.
void SetDepthThunk(void* manager, std::int32_t target, std::int32_t mode, std::uint32_t slice, bool readOnly) {
    const auto& s = GetSettings();
    if (auto* lamp = drawing.lamp;
        lamp && drawing.descriptor == 0 && drawing.data && target == targetLampMaps && freeSlices &&
        (s.lampKeepSlices || s.labLampScramble) && live.load(std::memory_order_relaxed) && sun::LiveEnabled()) {
        std::scoped_lock guard(lock);
        const auto want = lamp->lastSlice;
        if (s.labLampScramble && drawing.allocating && slice < maxSlices) {
            for (std::uint32_t b = maxSlices; b-- > 0;) {
                if (b != slice && b != want && (*freeSlices >> b & 1)) {  // as if the engine had handed out another free slice
                    *freeSlices = (*freeSlices | 1u << slice) & ~(1u << b);
                    slice = b;
                    At<std::uint32_t>(drawing.data, lampLayout->descriptorSlice) = slice;
                    break;
                }
            }
        }
        if (drawing.allocating && want < maxSlices && want != slice && slice < maxSlices && (*freeSlices >> want & 1)) {
            *freeSlices = (*freeSlices | 1u << slice) & ~(1u << want);  // give the engine's pick back, take the old slice
            slice = want;
            At<std::uint32_t>(drawing.data, lampLayout->descriptorSlice) = slice;
            ++counters.pinned;
        }
        // With kept slots (KeepSlices=1), a lamp that ended up in another slot than last frame drops its copy and draws in
        // full, its copy built again from the next still frames. Always copying in (the default), any slot gets the copy.
        if (s.lampKeepSlices && lamp->mode == Mode::Cached && want < maxSlices && slice != want) {
            lamp->mode = Mode::Full;
            lamp->staticValid = false;
            lamp->waited = false;
            ++counters.reassigned;
        }
        const bool cachedMode = lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden;
        if (cachedMode && s.lampKeepSlices && lamp->staticsOnly && slice == lamp->lastSlice && slice < maxSlices && sliceWriter[slice].first == lamp->light &&
            sliceWriter[slice].second == lamp->lastSerial) {
            mode = 4;  // SRTM_NO_CLEAR: the slice still holds the static map (3 is SRTM_RESTORE)
            lamp->intact = true;
            ++counters.intact;
        }
    }
    originalSetDepth(manager, target, mode, slice, readOnly);
}

constexpr std::uint8_t passPrologueSE[]{0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr std::uint8_t passPrologueAE[]{0x48, 0x8B, 0xC4, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00};
}  // namespace

void Written(std::uint8_t* descriptor) {
    if (!installed || !descriptor || At<std::int32_t>(descriptor, lampLayout->descriptorTarget) != targetLampMaps || !At<std::uint8_t>(descriptor, lampLayout->descriptorBind))
        return;
    const auto slice = At<std::uint32_t>(descriptor, lampLayout->descriptorSlice);
    if (slice >= maxSlices) return;
    std::scoped_lock guard(lock);
    sliceWriter[slice] = {nullptr, ++sliceSerial};
}

// The end of a lamp's or sun cascade's frame, once its last map is drawn: the Wait and Build copies (lock held).
void FinishFrame(Lamp* lamp) {
    // Its slice holds only the static map when nothing else was drawn over it.
    lamp->started = false;
    lamp->staticsOnly = lamp->passesDrawn == 0 && lamp->staticValid &&
                        (lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden) && (lamp->intact || lamp->frameTexture);
    const auto subresource = lamp->frameSubresource;
    auto* texture = lamp->splittable ? lamp->frameTexture : nullptr;
    switch (lamp->mode) {
    case Mode::Wait:
        if (texture && Ensure(waitCopy, waitDesc, texture, false)) {
            Copy(waitCopy, 0, texture, subresource);
            waitOwner = lamp;
            lamp->waited = true;
        }
        break;
    case Mode::Build: {
        lamp->statics.swap(lamp->recording);
        lamp->staticSet.swap(lamp->recordingSet);
        lamp->recording.clear();
        lamp->recordingSet.clear();
        bool retryLater = lamp->statics.empty() || lamp->statics.size() >= (lamp->sun ? maxSunCasters : maxCasters);
        // This frame drew only the static casters: it shows the Wait frame's full map, whatever becomes of the copy.
        if (texture && waitOwner == lamp) {
            if (!retryLater && Ensure(lamp->cache, lamp->cacheDesc, texture, true)) {
                Copy(lamp->cache, 0, texture, subresource);  // the static map
                lamp->staticValid = true;
                lamp->framesSince = 0;
                lamp->builtAt = std::chrono::steady_clock::now();
                lamp->noRoomUntil = {};
            } else {
                retryLater = true;
            }
            Copy(texture, subresource, waitCopy, 0);
        } else {
            ++counters.copyFailed;
            retryLater = true;
        }
        if (retryLater) {
            lamp->noRoomUntil = std::chrono::steady_clock::now() + 5s;
            lamp->statics.clear();
            lamp->staticSet.clear();
        }
        waitOwner = nullptr;
        lamp->waited = false;
        break;
    }
    default:
        if (waitOwner == lamp && lamp->mode != Mode::Wait) waitOwner = nullptr;
        lamp->waited = false;
        break;
    }
}

// Diagnostics: the lamps' culls (BSShadowLight::Accumulate, vtable slot 9 of the spot and omni lamps), timed.
using AccumulateFn = void (*)(void* light, std::uint32_t& count, std::uint32_t channel, RE::NiAVObject* scene, std::uint8_t vrFlag);
std::array<AccumulateFn, 2> originalAccumulate{};
// Timing experiment ([Lab] LampSkipCull): a lamp that drew from its static copy last frame skips the gather and only gets
// what Accumulate sets besides it (BSShadowFrustumLight / BSShadowParabolicLight::Accumulate, SE 1.5.97, Ghidra Combined): its
// first accumulator's shadow index (+0x160) and mask bit (+0x164), and the shadow light count raised by its map count. Its
// moving casters and the geometry it lights are not gathered, so its lighting is wrong: for measuring only.
bool SkippedCull(void* light, std::uint32_t& count) {
    if (!skipCull.load(std::memory_order_relaxed) || REL::Module::IsVR() || !live.load(std::memory_order_relaxed)) return false;
    {
        std::scoped_lock guard(lock);
        const Lamp* lamp = Find(light, false);
        if (!lamp || lamp->mode != Mode::Cached) return false;
        ++counters.cullsSkipped;
    }
    auto* data = At<std::uint8_t*>(light, lightDescriptors);
    const auto maps = At<std::uint32_t>(light, lightCount);
    if (!data || maps == 0 || maps > maxDescriptors) return false;
    if (auto* accumulator = At<std::uint8_t*>(data, 0x48)) {
        const auto index = count + 1;
        At<std::int32_t>(accumulator, 0x160) = static_cast<std::int32_t>(index);
        At<std::int32_t>(accumulator, 0x164) = count < 0x1F ? static_cast<std::int32_t>(1u << (index - 1)) : 0;
    }
    count += maps;
    return true;
}

template <int Kind>
void AccumulateThunk(void* light, std::uint32_t& count, std::uint32_t channel, RE::NiAVObject* scene, std::uint8_t vrFlag) {
    if (SkippedCull(light, count)) return;
    const auto began = Ticks();
    originalAccumulate[Kind](light, count, channel, scene, vrFlag);
    const auto spent = static_cast<std::uint64_t>(Ticks() - began);
    std::scoped_lock guard(lock);
    if (const Lamp* lamp = Find(light, false)) {
        counters.cullTicks[static_cast<std::size_t>(lamp->mode)] += spent;
        ++counters.culls[static_cast<std::size_t>(lamp->mode)];
    } else {
        counters.cullOtherTicks += spent;
        ++counters.cullsOther;
    }
}
void HookCulls() {
    for (int kind = 0; kind < 2; ++kind) {
        auto* slot = reinterpret_cast<std::uintptr_t*>((kind ? parabolicVtable : frustumVtable) + 9 * sizeof(std::uintptr_t));
        const auto thunk = kind ? reinterpret_cast<std::uintptr_t>(&AccumulateThunk<1>) : reinterpret_cast<std::uintptr_t>(&AccumulateThunk<0>);
        originalAccumulate[kind] = reinterpret_cast<AccumulateFn>(*slot);
        REL::safe_write(reinterpret_cast<std::uintptr_t>(slot), &thunk, sizeof(thunk));
    }
    cullHooked = true;
    logger::info("Diagnostics: lamp culls timed (spot {} in {}, omni {} in {})", reinterpret_cast<const void*>(originalAccumulate[0]),
                 patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalAccumulate[0])), reinterpret_cast<const void*>(originalAccumulate[1]),
                 patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalAccumulate[1])));
}

bool Render(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags, RenderFn original) {
    if (!installed || !light || !LampsAreOurs()) return false;
    if (!IsLamp(light) || !At<void*>(light, lightDescriptors) || IndexOf(light, descriptor) < 0) {
        original(light, descriptor, count, flags);  // another light (or a lamp's focus map) drawing into the slices
        Written(descriptor);
        return true;
    }
    const int i = IndexOf(light, descriptor);
    const bool active = live.load(std::memory_order_relaxed) && sun::LiveEnabled();
    if (!active) {
        if (GetSettings().diagnostics && i == 0) {
            std::scoped_lock guard(lock);
            CheckReset();
            Report();
            ++counters.modes[static_cast<std::size_t>(Mode::Full)];
            ++counters.fullOff;
        }
        original(light, descriptor, count, flags);
        Written(descriptor);
        return true;
    }
    Lamp* lamp = nullptr;
    {
        std::scoped_lock guard(lock);
        CheckReset();
        Report();
        if (i == 0) {
            UpdateRest();
            lamp = Find(light, true);
            if (lamp) {
                lamp->mode = Decide(*lamp, light);
                ++counters.modes[static_cast<std::size_t>(lamp->mode)];
                lamp->started = true;
                lamp->drawn = 0;
                lamp->frameTexture = nullptr;
                lamp->intact = false;
                lamp->passesDrawn = 0;
                if (lamp->mode == Mode::Build) {
                    lamp->recording.clear();
                    lamp->recordingSet.clear();
                }
            }
        } else {
            lamp = Find(light, false);
            if (lamp && !lamp->started) lamp = nullptr;  // no first map this frame: drawn as the game does
        }
    }
    const bool timed = GetSettings().diagnostics;
    const auto began = timed ? Ticks() : 0;
    if (lamp && i == 0 && frames::Install() && GetSettings().lampAuto) frames::SetCallback(&OnFrame);  // the clock also numbers frames
    drawing = {lamp, i, descriptor, At<std::int32_t>(descriptor, lampLayout->descriptorTarget) == -1};
    original(light, descriptor, count, flags);
    drawing = {};
    if (!lamp) Written(descriptor);
    const auto spent = timed ? static_cast<std::uint64_t>(Ticks() - began) : 0;
    std::scoped_lock guard(lock);
    if (timed) {
        counters.drawTicks += spent;
        if (lamp) {
            counters.modeTicks[static_cast<std::size_t>(lamp->mode)] += spent;
            ++counters.modeMaps[static_cast<std::size_t>(lamp->mode)];
        }
        if (lamp && lamp->intact) {
            counters.intactTicks += spent;
            ++counters.intactMaps;
        } else {
            counters.otherTicks += spent;
            ++counters.otherMaps;
        }
    }
    if (!lamp || lamp->light != light) return true;
    lamp->drawn |= 1u << i;
    CameraBytes(At<void*>(descriptor, lampLayout->descriptorCamera), lamp->cameraState[i].data());
    if (i == 0 && At<std::int32_t>(descriptor, lampLayout->descriptorTarget) == targetLampMaps && At<std::uint8_t>(descriptor, lampLayout->descriptorBind)) {
        const auto slice = At<std::uint32_t>(descriptor, lampLayout->descriptorSlice);
        if (slice < maxSlices) {
            sliceWriter[slice] = {light, ++sliceSerial};
            lamp->lastSlice = slice;
            lamp->lastSerial = sliceSerial;
        }
    }
    // RenderMap binds (and clears) a descriptor's slice only when its bind flag is set: an omni lamp's second hemisphere has
    // it clear and draws into the slice the first bound.
    if (i == 0) lamp->splittable = At<std::uint8_t>(descriptor, lampLayout->descriptorBind) != 0 && At<std::int32_t>(descriptor, lampLayout->descriptorTarget) == targetLampMaps;
    else if (At<std::uint8_t>(descriptor, lampLayout->descriptorBind) != 0) lamp->splittable = false;
    if (lamp->drawn != (1u << lamp->count) - 1) return true;
    // The lamp's last map of this frame is drawn.
    FinishFrame(lamp);
    return true;
}

// A sun cascade's main map, redrawn (the staggered cascades decided not to keep it): while the view and the sun stand still,
// its static casters come from a copy and only the moving ones are drawn, as for a lamp. The volumetric-light map draws as
// the game does.
bool RenderSun(void* light, std::uint8_t* descriptor, int cascade, std::uint32_t* count, std::uint32_t flags, RenderFn original) {
    const auto& s = GetSettings();
    if (!installed || !s.sunStaticCache || compat::Csx() || !sunCacheLive.load(std::memory_order_relaxed) ||
        !live.load(std::memory_order_relaxed) || !sun::LiveEnabled() || !light || !descriptor || cascade < 0 ||
        (flags & volumetricPass) ||
        (compat::ForeignCascades() >> cascade & 1))
        return false;
    Lamp* lamp = nullptr;
    {
        std::scoped_lock guard(lock);
        CheckReset();
        Report();
        lamp = Find(descriptor, true);
        if (!lamp) return false;
        lamp->mode = DecideSun(*lamp, light, descriptor);
        ++counters.sunModes[static_cast<std::size_t>(lamp->mode)];
        lamp->started = true;
        lamp->drawn = 0;
        lamp->frameTexture = nullptr;
        lamp->intact = false;
        lamp->passesDrawn = 0;
        if (lamp->mode == Mode::Build) {
            lamp->recording.clear();
            lamp->recordingSet.clear();
        }
    }
    if (s.lampAuto && frames::Install()) frames::SetCallback(&OnFrame);
    const bool timed = s.diagnostics;
    const auto began = timed ? Ticks() : 0;
    drawing = {lamp, 0, descriptor, false};
    original(light, descriptor, count, flags);
    drawing = {};
    const auto spent = timed ? static_cast<std::uint64_t>(Ticks() - began) : 0;
    std::scoped_lock guard(lock);
    if (timed) {
        counters.sunTicks += spent;
        ++counters.sunMaps;
    }
    if (lamp->light != descriptor || !lamp->sun) return true;
    CameraBytes(At<void*>(descriptor, lampLayout->descriptorCamera), lamp->cameraState[0].data());
    lamp->splittable = At<std::uint8_t>(descriptor, lampLayout->descriptorBind) != 0;  // RenderMap bound (and cleared) its slice
    lamp->drawn = 1;
    FinishFrame(lamp);
    return true;
}

void Reset() { resetRequested.store(true); }

void ReportCensus(double seconds) {
    if (!census.passes) return;
    logger::info("Sun cascade caster draws: {} in {} maps ({:.0f} per second); instanced drawing could merge {} of them ({:.1f}%) into {} "
                 "repeated meshes; {} could be instanced at all",
                 census.passes, census.maps, static_cast<double>(census.passes) / seconds, census.repeats,
                 100.0 * static_cast<double>(census.repeats) / static_cast<double>(census.passes), census.groups, census.eligible);
    census = {};
}

void SetSunCascadeDraw(int cascade) {
    sunCascadeDraw = cascade;
    censusGroups.clear();
    if (cascade >= 0) ++census.maps;
}

void ToggleSunCache() {
    const bool now = !sunCacheLive.load();
    sunCacheLive.store(now);
    logger::info("Development toggle: sun cascade static copies {}", now ? "on" : "off");
}

namespace {
// The lamps' shadow maps: BSShaderRenderTargets::Create (100458/107175) builds SHADOWMAPS (8 slices) with the sun
// cascades' properties, at the game's shadow map size. RenderMap sizes a lamp's viewport from the created target
// (RenderTargetManager's stored properties), not from the setting, so a smaller lamp target needs nothing else.
using CreateDepthFn = void (*)(void* manager, std::uint32_t target, const RE::BSGraphics::DepthStencilTargetProperties* properties);
CreateDepthFn originalCreateDepth = nullptr;
std::uint32_t createdLampSize = 0, gameLampSize = 0;

void CreateDepthThunk(void* manager, std::uint32_t target, const RE::BSGraphics::DepthStencilTargetProperties* properties) {
    const auto cap = GetSettings().lampMaxResolution;
    if (target != static_cast<std::uint32_t>(targetLampMaps) || !properties || !cap || (properties->width <= cap && properties->height <= cap)) {
        if (target == static_cast<std::uint32_t>(targetLampMaps) && properties) createdLampSize = gameLampSize = properties->width;
        originalCreateDepth(manager, target, properties);
        return;
    }
    auto capped = *properties;  // the caller's properties also served the sun cascades
    capped.width = std::min(capped.width, cap);
    capped.height = std::min(capped.height, cap);
    gameLampSize = properties->width;
    createdLampSize = capped.width;
    logger::info("Lamp shadow maps: {}x{} ({} slices), the game's {}x{} capped by [LampShadows] MaxResolution", capped.width, capped.height,
                 capped.arraySize, properties->width, properties->height);
    originalCreateDepth(manager, target, &capped);
}
}  // namespace

bool InstallMapSize(bool renderHooked) {
    const auto cap = GetSettings().lampMaxResolution;
    if (!cap) {
        logger::info("Lamp shadow maps: at the game's size (MaxResolution=0)");
        return false;
    }
    if (REL::Module::IsVR()) {
        logger::info("Lamp shadow maps: at the game's size on Skyrim VR (MaxResolution applies to SE and AE)");
        return false;
    }
    if (!renderHooked) {
        logger::info("Lamp shadow maps: at the game's size (the shadow map render is not hooked, so omni lamps' map areas cannot follow)");
        return false;
    }
    // The fifth depth target BSShaderRenderTargets::Create makes; Community Shaders replaces the fourth (+0x9DC, the
    // volumetric lighting map) and the precipitation mask, not this one.
    const auto site = REL::RelocationID(100458, 107175).address() + 0x9FA;
    const auto create = REL::RelocationID(75639, 77446).address();
    const auto original = patch::HookCall("Lamp shadow map creation", site, create, reinterpret_cast<const void*>(&CreateDepthThunk));
    if (!original) return false;
    originalCreateDepth = reinterpret_cast<CreateDepthFn>(original);
    logger::info("Lamp shadow maps: capped at {}x{} when the game's shadow maps are larger", cap, cap);
    return true;
}
std::uint32_t MapSize() noexcept { return createdLampSize; }
std::uint32_t GameMapSize() noexcept { return gameLampSize; }
void FitMapArea(std::uint8_t* descriptor) noexcept {
    if (!descriptor || !createdLampSize || createdLampSize == gameLampSize || !gameLampSize) return;
    const auto target = At<std::int32_t>(descriptor, flatLamps.descriptorTarget);
    if (target != -1 && target != targetLampMaps) return;
    // An omni lamp's hemisphere area in pixels (left, right, bottom, top), set from the game's map size when the light was
    // made (BSShadowParabolicLight's constructor). RenderMap divides the created target's size by it to place an
    // orthographic hemisphere in its half of the slice, so it has to be in the created target's pixels.
    auto* area = reinterpret_cast<std::uint32_t*>(descriptor + 0xD0);
    if (area[1] != gameLampSize) return;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        logger::info("Lamp shadow maps: an omni lamp's hemisphere area {}..{} x {}..{} moved to the {} map", area[0], area[1], area[3], area[2], createdLampSize);
    for (int i = 0; i < 4; ++i) area[i] = static_cast<std::uint32_t>(static_cast<std::uint64_t>(area[i]) * createdLampSize / gameLampSize);
}

void FitSunFocusMap(std::uint8_t* descriptor) noexcept {
    if (!descriptor || !createdLampSize || !gameLampSize || createdLampSize == gameLampSize) return;
    const auto target = At<std::int32_t>(descriptor, flatLamps.descriptorTarget);
    if (target != -1 && target != targetLampMaps) return;
    // A sun focus map's area in pixels (left, right, bottom, top): the directional light sets it whenever it updates its
    // focus maps (SE 0x141304DA0), from 0 to a size that shrinks with the focused object's distance, at most the game's map
    // size. RenderMap widens the frustum by the created size over that area, so the map fills that corner of its slice, and
    // the shader samples the same share of the slice. Moved to the created size, both still agree. The game sets the area
    // again on its next update, so the values written here are kept to tell a moved area from a new one.
    using Area = std::array<std::uint32_t, 4>;
    static std::mutex guard;
    static std::array<std::pair<const std::uint8_t*, Area>, 8> moved{};
    static std::size_t next = 0;
    auto* area = reinterpret_cast<std::uint32_t*>(descriptor + 0xD0);
    const Area found{area[0], area[1], area[2], area[3]};
    std::scoped_lock held(guard);
    auto slot = std::ranges::find(moved, descriptor, &std::pair<const std::uint8_t*, Area>::first);
    if (slot != moved.end() && slot->second == found) return;  // moved already, not set again since
    if (slot == moved.end()) slot = moved.begin() + (next++ % moved.size());
    static std::uint32_t logged = 0;
    if (logged < 3) {
        ++logged;
        logger::info("Lamp shadow maps: a sun focus map's area {}..{} x {}..{} in target {}{}", found[0], found[1], found[3], found[2], target,
                     GetSettings().labFocusFit ? std::format(" moved to the {} map", createdLampSize) : std::string(" left as it is ([Lab] FocusFit=0)"));
    }
    if (!GetSettings().labFocusFit) return;
    for (int i = 0; i < 4; ++i) area[i] = static_cast<std::uint32_t>(static_cast<std::uint64_t>(area[i]) * createdLampSize / gameLampSize);
    *slot = {descriptor, Area{area[0], area[1], area[2], area[3]}};
}

bool Install() {
    const auto& s = GetSettings();
    if (!s.lampReuse) {
        if (REL::Module::IsVR()) logger::info("Lamp shadow reuse off on Skyrim VR ([VR] LampReuse=0)");
        else logger::info("Lamp shadow reuse off (Reuse=0)");
        return false;
    }
    lampLayout = REL::Module::IsVR() ? &vrLamps : &flatLamps;
    if (compat::Lamplighter()) {
        logger::info("Lamp shadow reuse off: Lamplighter draws and caches the lamps' shadows itself");
        return false;
    }
    if (compat::BottledLampCache()) {
        logger::info("Lamp shadow reuse off: the shader mod's local light shadows (EnableLocalShadows) cache the lamps' shadows itself");
        return false;
    }
    if (compat::SpsLampCache()) {
        logger::info("Lamp shadow reuse off: SPS's shadow cache for static lights owns the lamps on this runtime");
        return false;
    }
    frustumVtable = RE::VTABLE_BSShadowFrustumLight[0].address();
    parabolicVtable = RE::VTABLE_BSShadowParabolicLight[0].address();
    // RenderMap's draw call: the copy has to land between its clear and its draw. SPS (AE) hooks this call first when its
    // static-light cache is installed; this module then stays off.
    const auto drawSite = REL::RelocationID(100820, 107604).address() + lampLayout->renderMapDraw;
    const auto draw = REL::RelocationID(99789, 106436).address();
    std::int32_t relative = 0;
    std::memcpy(&relative, reinterpret_cast<const void*>(drawSite + 1), sizeof(relative));
    if (*reinterpret_cast<const std::uint8_t*>(drawSite) != 0xE8 || drawSite + 5 + relative != draw) {
        logger::warn("Lamp shadow reuse off: the shadow map draw call at {} is not the expected game call", reinterpret_cast<const void*>(drawSite));
        return false;
    }
    auto& trampoline = SKSE::GetTrampoline();
    const bool ae = REL::Module::IsAE();
    const bool shareSites = sun::PassSitesHooked();
    if (!shareSites) {
        const std::array<std::uintptr_t, 2> sites{REL::RelocationID(100852, 107642).address() + (ae ? 0x28F : 0x29E),
                                                  REL::RelocationID(100877, 107667).address() + (ae ? 0xED : 0x1E5)};
        for (const auto site : sites) {
            if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
                logger::warn("Lamp shadow reuse off: the batch renderer's pass draw at {} is not a call", reinterpret_cast<const void*>(site));
                return false;
            }
        }
        originalSite[0] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[0], reinterpret_cast<std::uintptr_t>(&SiteThunk<0>)));
        originalSite[1] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[1], reinterpret_cast<std::uintptr_t>(&SiteThunk<1>)));
        logger::info("Shadow caster draws: hooked the batch renderer's two pass-draw calls (were {} in {} and {} in {})",
                     reinterpret_cast<const void*>(originalSite[0]), patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalSite[0])),
                     reinterpret_cast<const void*>(originalSite[1]), patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalSite[1])));
    } else {
        logger::info("Shadow caster draws: sharing the sun module's two pass-draw call hooks (no duplicate hook)");
    }
    const auto pass = REL::RelocationID(100854, 107644).address();
    const bool chainEntry = !REL::Module::IsVR() && compat::DeferRenderHooks();
    const auto passStub = ae ? patch::HookEntry("Shadow caster draw entry", pass, passPrologueAE, 6, reinterpret_cast<const void*>(&PassThunk), chainEntry)
                             : patch::HookEntry("Shadow caster draw entry", pass, passPrologueSE, 5, reinterpret_cast<const void*>(&PassThunk), chainEntry);
    if (passStub) originalPass = reinterpret_cast<PassFn>(passStub);
    if (shareSites) sun::SetLampPassActive(true, originalPass != nullptr);
    originalDraw = reinterpret_cast<DrawFn>(SKSE::GetTrampoline().write_call<5>(drawSite, reinterpret_cast<std::uintptr_t>(&DrawThunk)));
    // Pinned slices: the free-slice mask read (mov ecx, [rip+x]) and the depth target call; Community Shaders' slot pin
    // patches the read, and then the engine's allocation is left as it is.
    const auto renderMap = REL::RelocationID(100820, 107604).address();
    const bool vrMaps = REL::Module::IsVR();
    const auto maskRead = renderMap + (vrMaps ? 0xE0 : ae ? 0xC0 : 0xBE);    // VR: mov ecx, [rip+x] at +0xE0 (Ghidra Combined)
    const auto setDepth = renderMap + (vrMaps ? 0x163 : ae ? 0x12D : 0x12B);  // VR: the non-stereo depth target call
    const auto* read = reinterpret_cast<const std::uint8_t*>(maskRead);
    if (read[0] == 0x8B && read[1] == 0x0D && *reinterpret_cast<const std::uint8_t*>(setDepth) == 0xE8) {
        std::int32_t disp = 0;
        std::memcpy(&disp, read + 2, sizeof(disp));
        freeSlices = reinterpret_cast<std::uint32_t*>(maskRead + 6 + disp);
        originalSetDepth = reinterpret_cast<SetDepthFn>(trampoline.write_call<5>(setDepth, reinterpret_cast<std::uintptr_t>(&SetDepthThunk)));
        logger::info("Lamp slices: pinned through the depth target call at {} (free-slice mask at {})", reinterpret_cast<const void*>(setDepth),
                     static_cast<const void*>(freeSlices));
    } else {
        logger::info("Lamp slices: the slot allocation at {} is not the game's code (another mod pins lamp slots); slices are not pinned",
                     reinterpret_cast<const void*>(maskRead));
    }
    skipCull.store(s.labLampSkipCull);
    if (s.diagnostics || s.labLampSkipCull || s.labTogglePart == "lampcull") HookCulls();
    installed = true;
    logger::info("Lamp shadow reuse installed: still lamps keep a copy of their static casters' shadows and draw moving casters on top, "
                 "refreshed every {} frames{}{}",
                 s.lampStillFrames, s.lampRefreshByTime ? " (above 60 FPS: as long as they last at 60 FPS)" : "",
                 s.lampSkipOffscreen ? "; lamps whose light is wholly off screen draw nothing and show their copy" : "");
    return true;
}
bool FilterPass(RE::BSRenderPass* pass, std::uint32_t technique, bool alphaTest) {
    if (!drawing.lamp && sunCascadeDraw < 0) return false;
    if (drawing.lamp && Skip(pass)) return true;
    if (sunCascadeDraw >= 0 && GetSettings().diagnostics) Count(pass, technique, alphaTest);
    return false;
}
bool SetViaSite(bool on) noexcept {
    const bool prev = viaSite;
    viaSite = on;
    return prev;
}
bool Installed() noexcept { return installed; }
bool SkipCullInstalled() noexcept { return cullHooked && !REL::Module::IsVR(); }
bool SkipCull() noexcept { return skipCull.load(); }
void SetSkipCull(bool on) noexcept { skipCull.store(on); }
bool Live() noexcept { return live.load(); }
void SetLive(bool on) noexcept { live.store(on); }
}  // namespace fss::lamps
