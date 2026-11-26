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
#include <unordered_set>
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
constexpr std::uint32_t descriptorStride = 0xF0, descriptorCamera = 0x40, descriptorTarget = 0x54, descriptorBind = 0xE8;
constexpr std::uint32_t bsLightNiLight = 0x48, bsLightPosition = 0x50;
constexpr std::uint32_t renderMapDraw = 0x167;
constexpr std::int32_t targetLampMaps = 4;  // RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS
constexpr std::size_t maxLamps = 12, maxCasters = 4096, maxSunCasters = 32768, maxDescriptors = 2, maxCacheBytes = 384ull << 20;
constexpr std::uint32_t volumetricPass = 0x100;  // RenderMap's flag for a sun cascade's volumetric-light map
constexpr std::uint32_t stableFrames = 3;
constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 3> cameraRanges{{{0x48, 0xB0}, {0x110, 0x150}, {0x150, 0x188}}};
constexpr std::size_t cameraBytes = 0x68 + 0x40 + 0x38;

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
    bool noRoom{};                 // no static copy for it (over the budget, or nothing static in its light): drawn as the game does
    bool intact{};                 // this frame kept last frame's statics-only slice as it was
    bool staticsOnly{};            // its slice holds its static map and nothing else
    std::uint32_t lastSlice{~0u};  // the slice it drew last, and that draw's serial
    std::uint64_t lastSerial{};
    std::uint32_t passesDrawn{};   // casters drawn into its map this frame
    std::vector<Caster> statics, recording;
    std::unordered_set<const void*> staticSet, recordingSet, movers;  // identities only, never dereferenced
    std::uint32_t drawn{};
    std::uint32_t stable{}, framesSince{};
    std::chrono::steady_clock::time_point builtAt{}, seen{};
    Texture* cache{};
    REX::W32::D3D11_TEXTURE2D_DESC cacheDesc{};
    Texture* frameTexture{};  // this frame's slice, as bound for the draw (the engine's texture)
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
DrawFn originalDraw = nullptr;
PassFn originalPass = nullptr;
std::array<PassFn, 2> originalSite{};
bool installed = false;
std::atomic<bool> sunCacheLive{true};  // [Lab] ToggleSunCache
std::atomic<bool> resetRequested{false};

struct Counters {
    std::array<std::uint64_t, static_cast<std::size_t>(Mode::Count)> modes{}, sunModes{};
    std::uint64_t sunTicks{}, sunMaps{};
    std::uint64_t moved{}, due{}, copyFailed{}, skippedPasses{}, drawnPasses{}, otherPath{}, pinned{}, intact{}, copies{}, autoFull{};
    std::uint64_t drawTicks{};
    std::uint64_t intactTicks{}, intactMaps{}, otherTicks{}, otherMaps{};  // RenderMap CPU time of slices kept as they were / the rest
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
Choice lampChoice{"Lamps", tagLampFull, tagLampReuse, 0.0};
Choice sunChoice{"Sun cascade copies", tagSunFull, tagSunReuse, 0.005};

bool ReuseNow(const Choice& c) noexcept { return !GetSettings().lampAuto || (c.testing ? c.blockReuse : c.reuse); }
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
std::uint8_t* Descriptor(void* light, std::uint32_t i) noexcept { return At<std::uint8_t*>(light, lightDescriptors) + i * descriptorStride; }
int IndexOf(void* light, const std::uint8_t* descriptor) noexcept {
    const auto* data = At<std::uint8_t*>(light, lightDescriptors);
    if (!data || descriptor < data) return -1;
    const auto offset = static_cast<std::size_t>(descriptor - data);
    if (offset % descriptorStride) return -1;
    const auto i = offset / descriptorStride;
    return i < DescriptorCount(light) ? static_cast<int>(i) : -1;
}
void CameraBytes(void* camera, std::uint8_t* out) noexcept {
    std::size_t at = 0;
    for (const auto& [begin, end] : cameraRanges) {
        std::memcpy(out + at, static_cast<std::uint8_t*>(camera) + begin, end - begin);
        at += end - begin;
    }
}
float Radius(void* light) noexcept {
    auto* niLight = At<RE::NiLight*>(light, bsLightNiLight);
    return niLight ? niLight->GetLightRuntimeData().radius.x : 0.0f;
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
bool Hidden(const RE::NiAVObject* object) {
    for (int depth = 0; object && depth < 8; ++depth, object = object->parent)
        if (object->GetAppCulled()) return true;
    return false;
}
// Static casters that moved, or were hidden or shown, since the static copy was drawn: they are moving casters from now on.
bool StaticsMoved(Lamp& lamp) {
    bool moved = false;
    for (const auto& c : lamp.statics) {
        auto* object = c.object.get();
        if (!object || object->parent != c.parent || std::memcmp(&object->world, c.world.data(), c.world.size()) != 0 || Hidden(object) != c.hidden) {
            lamp.movers.insert(object);
            moved = true;
        }
    }
    return moved;
}
bool Offscreen(void* light) {
    auto* camera = RE::Main::WorldRootCamera();
    if (!camera) return false;
    const RE::NiBound bound{At<RE::NiPoint3>(light, bsLightPosition), Radius(light)};
    return !RE::NiCamera::BoundInFrustum(bound, camera);
}

Mode DecideStill(Lamp& lamp, bool still, void* light);

// Once per frame of the lamp, at its first map: this frame's mode.
Mode Decide(Lamp& lamp, void* light) {
    const auto now = std::chrono::steady_clock::now();
    lamp.seen = now;
    if (ReuseNow()) ++lamp.framesSince;  // frames drawn in full by the automatic choice do not age its copy: a test stays fair
    const auto count = DescriptorCount(light);
    void* niLight = At<void*>(light, bsLightNiLight);
    bool same = lamp.niLight == niLight && lamp.count == count && count > 0;
    for (std::uint32_t i = 0; same && i < count; ++i) same = lamp.cameras[i] == At<void*>(Descriptor(light, i), descriptorCamera);
    if (!same) {
        const auto light0 = lamp.light;
        Forget(lamp);
        lamp.light = light0;
        lamp.seen = now;
        lamp.niLight = niLight;
        lamp.count = count;
        for (std::uint32_t i = 0; i < count; ++i) lamp.cameras[i] = At<void*>(Descriptor(light, i), descriptorCamera);
        return Mode::Full;
    }
    // The light stood still since the last draw (cameras bit for bit as then)?
    std::array<std::uint8_t, cameraBytes> state{};
    bool still = true;
    for (std::uint32_t i = 0; still && i < count; ++i) {
        CameraBytes(lamp.cameras[i], state.data());
        still = state == lamp.cameraState[i];
    }
    return DecideStill(lamp, still, light);
}

// A sun cascade's frame (a redraw: kept cascades never get here): its camera is fitted to the view every frame, so it stands
// still only while the view and the sun do.
Mode DecideSun(Lamp& lamp, void* light, std::uint8_t* descriptor) {
    const auto now = std::chrono::steady_clock::now();
    lamp.seen = now;
    if (ReuseNow(sunChoice)) ++lamp.framesSince;
    void* camera = At<void*>(descriptor, descriptorCamera);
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
    if (!sun::LiveEnabled() || !s.lampReuse || !lamp.splittable || lamp.noRoom) return Mode::Full;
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
        if (light && s.lampSkipOffscreen && Offscreen(light)) return Mode::Hidden;
        if (StaticsMoved(lamp)) {
            ++counters.moved;
            lamp.staticValid = false;
        } else if (lamp.framesSince >= 64 || (lamp.framesSince >= frames && aged)) {
            ++counters.due;
            lamp.staticValid = false;
        } else {
            return Mode::Cached;
        }
    }
    if (lamp.stable < stableFrames) return Mode::Full;
    if (waitOwner && waitOwner != &lamp && now - waitOwner->seen > 250ms) {  // it left the shadow lights between Wait and Build
        waitOwner->waited = false;
        waitOwner = nullptr;
    }
    if (waitOwner && waitOwner != &lamp) return Mode::Full;  // another lamp is between its Wait and Build frames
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
                     "taken back {}, kept as they were {}, copied in {}, copies failed {}; lamp map drawing {:.3f} ms per second; copies {} MB",
                     modes, c.moved, c.due, c.skippedPasses, c.drawnPasses, c.otherPath, c.pinned, c.intact, c.copies, c.copyFailed,
                     TickMs(c.drawTicks) / s.reportSeconds, cacheBytes >> 20);
        if (s.sunStaticCache) {
            std::string sunModes;
            for (std::size_t m = 0; m < c.sunModes.size(); ++m) sunModes += std::format("{}{} {}", m ? ", " : "", modeNames[m], c.sunModes[m]);
            logger::info("Sun cascade static copies: {}; {:.4f} ms CPU per redrawn map ({} maps)", sunModes,
                         c.sunMaps ? TickMs(c.sunTicks) / c.sunMaps : 0.0, c.sunMaps);
        }
        logger::info("Lamp maps, CPU per map: kept as they were {:.4f} ms ({} maps), others {:.4f} ms ({} maps)",
                     c.intactMaps ? TickMs(c.intactTicks) / c.intactMaps : 0.0, c.intactMaps, c.otherMaps ? TickMs(c.otherTicks) / c.otherMaps : 0.0,
                     c.otherMaps);
        if (frames::Installed()) {
            for (const Choice* a : {&lampChoice, &sunChoice}) {
                if (a == &sunChoice && !s.sunStaticCache) continue;
                logger::info("{}, automatic choice: {}; tests {} (copies kept {}, full drawing kept {}, abandoned {}); last test {:.3f} ms "
                             "per frame with copies, {:.3f} ms without; hitches left out {}",
                             a->name, a->testing ? "testing" : a->reuse ? "copies" : "full drawing", a->tests, a->keptReuse, a->keptFull,
                             a->abandoned, a->lastReuseMs, a->lastFullMs, a->hitches);
            }
            logger::info("Frames drawn in full by the automatic choice {}; the game waits in Present {:.0f}% of the frame", c.autoFull,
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

REX::W32::ID3D11DeviceContext* GameContext() { return RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context; }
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
    auto* context = RE::BSGraphics::Renderer::GetSingleton()->GetRuntimeData().context;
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
        if (lamp.recording.size() < (lamp.sun ? maxSunCasters : maxCasters) && lamp.recordingSet.insert(geometry).second) {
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
    viaSite = true;
    originalSite[Site](pass, technique, alphaTest, flags);
    viaSite = false;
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
        if ((lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden) && !lamp->intact) {
            if (lamp->frameTexture && lamp->cache && lamp->staticValid) {
                d3d::CopyWhileUnbound(GameContext(), lamp->frameTexture, subresource, lamp->cache, 0);
                ++counters.copies;
            } else {
                ++counters.copyFailed;
                lamp->mode = Mode::Full;  // this frame draws everything
                lamp->noRoom = true;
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
    if (auto* lamp = drawing.lamp; lamp && drawing.descriptor == 0 && drawing.data && target == targetLampMaps && freeSlices) {
        std::scoped_lock guard(lock);
        const auto want = lamp->lastSlice;
        if (drawing.allocating && want < maxSlices && want != slice && slice < maxSlices && (*freeSlices >> want & 1)) {
            *freeSlices = (*freeSlices | 1u << slice) & ~(1u << want);  // give the engine's pick back, take the old slice
            slice = want;
            At<std::uint32_t>(drawing.data, 0x58) = slice;
            ++counters.pinned;
        }
        const bool cachedMode = lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden;
        if (cachedMode && lamp->staticsOnly && slice == lamp->lastSlice && slice < maxSlices && sliceWriter[slice].first == lamp->light &&
            sliceWriter[slice].second == lamp->lastSerial) {
            mode = 3;  // no clear: the slice still holds the static map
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
    if (!installed || !descriptor || At<std::int32_t>(descriptor, descriptorTarget) != targetLampMaps || !At<std::uint8_t>(descriptor, descriptorBind))
        return;
    const auto slice = At<std::uint32_t>(descriptor, 0x58);
    if (slice >= maxSlices) return;
    std::scoped_lock guard(lock);
    sliceWriter[slice] = {nullptr, ++sliceSerial};
}

// The end of a lamp's or sun cascade's frame, once its last map is drawn: the Wait and Build copies (lock held).
void FinishFrame(Lamp* lamp) {
    // Its slice holds only the static map when nothing else was drawn over it.
    lamp->started = false;
    lamp->staticsOnly = (lamp->mode == Mode::Cached || lamp->mode == Mode::Hidden) && lamp->passesDrawn == 0 && lamp->staticValid &&
                        (lamp->intact || lamp->frameTexture);
    const auto subresource = lamp->frameSubresource;
    auto* texture = lamp->splittable ? lamp->frameTexture : nullptr;
    switch (lamp->mode) {
    case Mode::Wait:
        if (texture && Ensure(waitCopy, waitDesc, texture, false)) {
            d3d::CopyWhileUnbound(GameContext(), waitCopy, 0, texture, subresource);
            waitOwner = lamp;
            lamp->waited = true;
        }
        break;
    case Mode::Build:
        lamp->statics.swap(lamp->recording);
        lamp->staticSet.swap(lamp->recordingSet);
        lamp->recording.clear();
        lamp->recordingSet.clear();
        if (lamp->statics.empty() || lamp->statics.size() >= (lamp->sun ? maxSunCasters : maxCasters)) lamp->noRoom = true;  // nothing static worth a copy
        // This frame drew only the static casters: it shows the Wait frame's full map, whatever becomes of the copy.
        if (texture && waitOwner == lamp) {
            if (!lamp->noRoom && Ensure(lamp->cache, lamp->cacheDesc, texture, true)) {
                d3d::CopyWhileUnbound(GameContext(), lamp->cache, 0, texture, subresource);  // the static map
                lamp->staticValid = true;
                lamp->framesSince = 0;
                lamp->builtAt = std::chrono::steady_clock::now();
            } else {
                lamp->noRoom = true;
            }
            d3d::CopyWhileUnbound(GameContext(), texture, subresource, waitCopy, 0);
        } else {
            ++counters.copyFailed;
            lamp->noRoom = true;
        }
        waitOwner = nullptr;
        lamp->waited = false;
        break;
    default:
        if (waitOwner == lamp && lamp->mode != Mode::Wait) waitOwner = nullptr;
        lamp->waited = false;
        break;
    }
}

bool Render(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags, RenderFn original) {
    if (!installed || !light || !LampsAreOurs()) return false;
    if (!IsLamp(light) || !At<void*>(light, lightDescriptors) || IndexOf(light, descriptor) < 0) {
        original(light, descriptor, count, flags);  // another light (or a lamp's focus map) drawing into the slices
        Written(descriptor);
        return true;
    }
    const int i = IndexOf(light, descriptor);
    Lamp* lamp = nullptr;
    {
        std::scoped_lock guard(lock);
        CheckReset();
        Report();
        if (i == 0) {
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
    const auto began = Ticks();
    if (lamp && i == 0 && GetSettings().lampAuto && !frames::Installed() && frames::Install()) frames::SetCallback(&OnFrame);
    drawing = {lamp, i, descriptor, At<std::int32_t>(descriptor, descriptorTarget) == -1};
    original(light, descriptor, count, flags);
    drawing = {};
    if (!lamp) Written(descriptor);
    const auto spent = static_cast<std::uint64_t>(Ticks() - began);
    std::scoped_lock guard(lock);
    counters.drawTicks += spent;
    if (lamp && lamp->intact) {
        counters.intactTicks += spent;
        ++counters.intactMaps;
    } else {
        counters.otherTicks += spent;
        ++counters.otherMaps;
    }
    if (!lamp || lamp->light != light) return true;
    lamp->drawn |= 1u << i;
    CameraBytes(At<void*>(descriptor, descriptorCamera), lamp->cameraState[i].data());
    if (i == 0 && At<std::int32_t>(descriptor, descriptorTarget) == targetLampMaps && At<std::uint8_t>(descriptor, descriptorBind)) {
        const auto slice = At<std::uint32_t>(descriptor, 0x58);
        if (slice < maxSlices) {
            sliceWriter[slice] = {light, ++sliceSerial};
            lamp->lastSlice = slice;
            lamp->lastSerial = sliceSerial;
        }
    }
    // RenderMap binds (and clears) a descriptor's slice only when its bind flag is set: an omni lamp's second hemisphere has
    // it clear and draws into the slice the first bound.
    if (i == 0) lamp->splittable = At<std::uint8_t>(descriptor, descriptorBind) != 0 && At<std::int32_t>(descriptor, descriptorTarget) == targetLampMaps;
    else if (At<std::uint8_t>(descriptor, descriptorBind) != 0) lamp->splittable = false;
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
    if (!installed || !s.sunStaticCache || !sunCacheLive.load(std::memory_order_relaxed) || !light || !descriptor || cascade < 0 ||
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
    if (s.lampAuto && !frames::Installed() && frames::Install()) frames::SetCallback(&OnFrame);
    const auto began = Ticks();
    drawing = {lamp, 0, descriptor, false};
    original(light, descriptor, count, flags);
    drawing = {};
    const auto spent = static_cast<std::uint64_t>(Ticks() - began);
    std::scoped_lock guard(lock);
    counters.sunTicks += spent;
    ++counters.sunMaps;
    if (lamp->light != descriptor || !lamp->sun) return true;
    CameraBytes(At<void*>(descriptor, descriptorCamera), lamp->cameraState[0].data());
    lamp->splittable = At<std::uint8_t>(descriptor, descriptorBind) != 0;  // RenderMap bound (and cleared) its slice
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

bool Install() {
    const auto& s = GetSettings();
    if (!s.lampReuse) {
        logger::info("Lamp shadow reuse off (Reuse=0)");
        return false;
    }
    if (REL::Module::IsVR()) {
        logger::info("Lamp shadow reuse: not available on Skyrim VR in this version");
        return false;
    }
    if (compat::Lamplighter()) {
        logger::info("Lamp shadow reuse off: Lamplighter draws and caches the lamps' shadows itself");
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
    const auto drawSite = REL::RelocationID(100820, 107604).address() + renderMapDraw;
    const auto draw = REL::RelocationID(99789, 106436).address();
    std::int32_t relative = 0;
    std::memcpy(&relative, reinterpret_cast<const void*>(drawSite + 1), sizeof(relative));
    if (*reinterpret_cast<const std::uint8_t*>(drawSite) != 0xE8 || drawSite + 5 + relative != draw) {
        logger::warn("Lamp shadow reuse off: the shadow map draw call at {} is not the expected game call", reinterpret_cast<const void*>(drawSite));
        return false;
    }
    const bool ae = REL::Module::IsAE();
    const std::array<std::uintptr_t, 2> sites{REL::RelocationID(100852, 107642).address() + (ae ? 0x28F : 0x29E),
                                              REL::RelocationID(100877, 107667).address() + (ae ? 0xED : 0x1E5)};
    for (const auto site : sites) {
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
            logger::warn("Lamp shadow reuse off: the batch renderer's pass draw at {} is not a call", reinterpret_cast<const void*>(site));
            return false;
        }
    }
    auto& trampoline = SKSE::GetTrampoline();
    originalSite[0] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[0], reinterpret_cast<std::uintptr_t>(&SiteThunk<0>)));
    originalSite[1] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[1], reinterpret_cast<std::uintptr_t>(&SiteThunk<1>)));
    logger::info("Shadow caster draws: hooked the batch renderer's two pass-draw calls (were {} in {} and {} in {})",
                 reinterpret_cast<const void*>(originalSite[0]), patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalSite[0])),
                 reinterpret_cast<const void*>(originalSite[1]), patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalSite[1])));
    const auto pass = REL::RelocationID(100854, 107644).address();
    const auto passStub = ae ? patch::HookEntry("Shadow caster draw entry", pass, passPrologueAE, 6, reinterpret_cast<const void*>(&PassThunk))
                             : patch::HookEntry("Shadow caster draw entry", pass, passPrologueSE, 5, reinterpret_cast<const void*>(&PassThunk));
    if (passStub) originalPass = reinterpret_cast<PassFn>(passStub);
    originalDraw = reinterpret_cast<DrawFn>(SKSE::GetTrampoline().write_call<5>(drawSite, reinterpret_cast<std::uintptr_t>(&DrawThunk)));
    // Pinned slices: the free-slice mask read (mov ecx, [rip+x]) and the depth target call; Community Shaders' slot pin
    // patches the read, and then the engine's allocation is left as it is.
    const auto renderMap = REL::RelocationID(100820, 107604).address();
    const auto maskRead = renderMap + (ae ? 0xC0 : 0xBE);
    const auto setDepth = renderMap + (ae ? 0x12D : 0x12B);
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
    installed = true;
    logger::info("Lamp shadow reuse installed: still lamps keep a copy of their static casters' shadows and draw moving casters on top, "
                 "refreshed every {} frames{}{}",
                 s.lampStillFrames, s.lampRefreshByTime ? " (above 60 FPS: as long as they last at 60 FPS)" : "",
                 s.lampSkipOffscreen ? "; lamps whose light is wholly off screen draw nothing and show their copy" : "");
    return true;
}
}  // namespace fss::lamps
