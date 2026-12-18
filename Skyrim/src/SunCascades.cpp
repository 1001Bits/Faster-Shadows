// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "SunCascades.h"

#include "CascadeCadence.h"
#include "Compat.h"
#include "FrameClock.h"
#include "GpuTimer.h"
#include "LampShadows.h"
#include "Patch.h"
#include "RainOcclusion.h"
#include "ReceiverDepth.h"
#include "ReceiverMask.h"
#include "Settings.h"

#include <Windows.h>

// BSShadowDirectionalLight (Ghidra, Combined: SE 1.5.97, AE 1.6.1170, AE 1.7.104, VR 1.4.15):
//   Accumulate (vfunc 0x09): for each cascade i, writes the accumulator's light bits, then
//     Cull(light, &descriptors[i], &shadowLightCount, &fullFrustumCullingProcessArray, i + 11)        100818 / 107602
//   which filters the full-frustum cull's geometry lists by the cascade camera into the cascade's accumulator and ends with
//   ++shadowLightCount. The accumulator is not emptied before (the call at its start is an empty stub in retail).
//   Render (vfunc 0x0A): with volumetric lighting on, RenderMap(light, &descriptors[i], &local, 0x100) per cascade into
//   VOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM slice i; then RenderMap(light, &descriptors[i], &renderCount, 0) per cascade into
//   SHADOWMAPS_ESRAM slice i                                                                             100820 / 107604
//   RenderMap releases the light's sceneAccumArray, increments the count, clears and binds the slice, draws the accumulator
//   (whose passes the draw consumes) and finally computes the descriptor's world-to-shadow matrix from the camera.
// A kept cascade therefore skips its cull and both of its renders, and gets the two side effects (the count, the released
// array) done here: its accumulator stays empty, its slices and its matrix stay those of its last draw. Community Shaders'
// ShadowmapCascadeRasterizerFix thunks the cascade call site of Render and counts its calls, so the skip sits in RenderMap's
// own entry, behind every caller.

namespace fss::sun {
namespace {
using CullFn = void (*)(void* light, std::uint8_t* descriptor, std::uint32_t* count, void* fullFrustum, std::uint32_t index);
using RenderFn = void (*)(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags);

struct Range {
    std::uint32_t begin, end;
};
struct Layout {
    std::uint32_t descriptorStride, descriptorCamera, descriptorCamera2, descriptorAccumulator, descriptorTarget, descriptorSlice, descriptorClear;
    std::array<Range, 2> descriptorState;  // world-to-shadow matrix; clip planes, units per texel and port
    std::array<Range, 3> cameraState;      // local and world transforms; world-to-camera; frustum and port
    std::uint32_t cameraFrustum;
    std::uint32_t lightSceneAccum, lightSplitEnds;
};
// SE and AE (CommonLibSSE-NG layouts, checked against Ghidra).
constexpr Layout flat{0xF0, 0x40, 0, 0x48, 0x54, 0x58, 0xE8, {{{0x00, 0x40}, {0x5C, 0xE0}}}, {{{0x48, 0xB0}, {0x110, 0x150}, {0x150, 0x188}}}, 0x150, 0x528, 0x5A4};
// VR 1.4.15: two cameras and accumulators per cascade; Render first copies camera 0's world transform into camera 1.
constexpr Layout vr{0x108, 0x40, 0x48, 0x50, 0x64, 0x70, 0x100, {{{0x00, 0x40}, {0x74, 0xF8}}}, {{{0x48, 0xB0}, {0x138, 0x178}, {0x1CC, 0x208}}}, 0x1CC, 0x588,
                    0x604};
constexpr std::uint32_t lightCount = 0x140, lightDescriptors = 0x148, lightDescriptorSize = 0x158;
constexpr std::int32_t targetSunMaps = 2, targetVolumetricMaps = 3;  // RENDER_TARGET_DEPTHSTENCIL
constexpr std::uint32_t volumetricPass = 0x100;
constexpr std::size_t maxState = 0x100;

template <class T>
T& At(void* base, std::uintptr_t offset) noexcept {
    return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(base) + offset);
}

const Layout* layout = &flat;
std::uintptr_t sunVtable = 0;
CullFn originalCull = nullptr;
RenderFn originalRender = nullptr;

// Skyrim VR 1.4.15 keeps a camera's live frustum outside the camera object: NiCamera's frustum setter (0x140CAAB50, Ghidra
// Combined) writes the per-eye frustum array (data +0x180, 0x1C bytes per eye) and the frustum buffer (+0x178), not the
// frustum at +0x1CC. The eye positions (+0x198, 0xC each) and rotations (+0x1B0, 0x24 each) sit beside it; each array's
// count is at +0x10 of its header. A kept cascade's camera is only whole with these.
struct VrEyes {
    bool valid{};
    std::array<std::uintptr_t, 4> storage{};  // frustum buffer, eye frusta, eye positions, eye rotations
    std::array<std::uint32_t, 3> counts{};
    std::array<std::uint8_t, 0x1C> buffer{};
    std::array<std::uint8_t, 2 * 0x1C> frusta{};
    std::array<std::uint8_t, 2 * 0xC> positions{};
    std::array<std::uint8_t, 2 * 0x24> rotations{};
};
constexpr std::uint32_t vrFrustumBuffer = 0x178, vrEyeFrusta = 0x180, vrEyePositions = 0x198, vrEyeRotations = 0x1B0;
constexpr std::uint32_t frustumBytes = 0x1C, positionBytes = 0xC, rotationBytes = 0x24;

struct Snapshot {
    bool valid{};
    std::uintptr_t camera{}, camera2{};
    std::array<std::uint8_t, maxState> descriptor{}, cameraBytes{}, camera2Bytes{};
    VrEyes eyes{}, eyes2{};
};

std::mutex lock;
CascadeCadence cadence;
CascadeView view{};
bool viewInterior = false;  // the player is in an interior cell this frame
std::array<Snapshot, maxCascades> snapshots{};
std::uintptr_t planLight = 0;
bool planned = false;
std::uint32_t kept = 0;     // cascades this frame's plan keeps
std::uint32_t pending = 0;  // cascades whose cull was skipped and not run since: their accumulator is empty
std::uint32_t culled = 0;   // cascades culled under the current plan and not drawn since: their draw stands for its view
std::chrono::steady_clock::time_point lastPlan{};
float frameMs = 0.0f;
std::atomic<bool> liveEnabled{true};
// The cascades cull and draw on one thread on every supported runtime (lab counters: two renders skipped per skipped
// cull). Should a cascade's render ever run on another thread than its plan, a render of the previous frame could meet
// this frame's plan: the staggering then stops for the session.
std::uint32_t planThread = 0;
bool threadsDiffer = false;
bool vrAccumulateFirst = false;
// Skyrim VR with its early shadow accumulation: a kept cascade is drained instead of skipped. Its cull and render run as the
// game's own, with the slice clear left out and every caster draw skipped at the batch renderer's two pass-draw calls, and
// the kept matrix written back after; the game then empties its accumulators itself.
using PassFn = void (*)(void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
std::array<PassFn, 2> originalPassSite{};
bool vrDrain = false;        // the pass-draw hooks are in place
bool drainMode = false;      // this frame's plan drains its kept cascades
bool flatDrain = false;      // SE/AE: the pass-draw hooks for the nearest and inner cascades' waits are in place
std::atomic<bool> lampPassActive{false};
std::atomic<bool> lampPassBackstop{false};
std::uint32_t drainMask = 0; // kept cascades whose cull runs and whose render is drained this frame
thread_local bool draining = false;
thread_local std::uint32_t drainSlice = ~0u;
// Skyrim VR 1.4.15: RenderMap (0x14134C370, Ghidra Combined) draws a cascade's first camera into a second depth target
// (descriptor +0x68/+0x6C, swapped every frame when 0x1436ED28C is set) and then copies that target's slice into the
// cascade's own map (ID3D11DeviceContext::CopySubresourceRegion at +0x241, same slice on both sides). A kept cascade draws
// nothing, so that copy would overwrite its kept map with the other buffer's older or foreign depth: shadows that are not
// there, jumping as the headset moves. While a kept cascade drains, that copy is left out.
using CopyRegionFn = void(__stdcall*)(void* context, void* destination, std::uint32_t destinationSubresource, std::uint32_t x, std::uint32_t y,
                                      std::uint32_t z, void* source, std::uint32_t sourceSubresource, const void* box);
// The copy is hooked at RenderMap's own call (CALL qword ptr [R10+0x170] at 0x14134C5B1): the context's table is a per-object
// copy that its owner rewrites, so a hook placed in it held for one call only (lab, 2026-11-29).
constexpr std::uintptr_t vrCopyCall = 0x134C5B1;
constexpr std::array<std::uint8_t, 7> vrCopyCallBytes{0x41, 0xFF, 0x92, 0x70, 0x01, 0x00, 0x00};
constexpr std::size_t copyRegionSlot = 46;  // ID3D11DeviceContext::CopySubresourceRegion
std::atomic<std::uint64_t> vrCopiesSkipped{0}, vrCopiesSeen{0};
bool vrCopyHooked = false;
void __stdcall CopySiteThunk(void* context, void* destination, std::uint32_t destinationSubresource, std::uint32_t x, std::uint32_t y,
                             std::uint32_t z, void* source, std::uint32_t sourceSubresource, const void* box) {
    if (draining) {
        vrCopiesSeen.fetch_add(1, std::memory_order_relaxed);
        if (destination != source && destinationSubresource == drainSlice && sourceSubresource == drainSlice && !box) {
            vrCopiesSkipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    const auto copy = reinterpret_cast<CopyRegionFn>((*static_cast<void***>(context))[copyRegionSlot]);
    copy(context, destination, destinationSubresource, x, y, z, source, sourceSubresource, box);
}
bool HookCopyRegion() {
    const auto site = REL::Module::get().base() + vrCopyCall;
    if (std::memcmp(reinterpret_cast<const void*>(site), vrCopyCallBytes.data(), vrCopyCallBytes.size()) != 0) {
        logger::warn("Skyrim VR: the eye-buffer copy call at {} is not the game's own (another mod changed it); kept cascades are not drained",
                     reinterpret_cast<const void*>(site));
        return false;
    }
    SKSE::GetTrampoline().write_call<5>(site, reinterpret_cast<std::uintptr_t>(&CopySiteThunk));
    REL::safe_fill(site + 5, 0x90, vrCopyCallBytes.size() - 5);
    vrCopyHooked = true;
    logger::info("Skyrim VR: kept cascades leave out the eye-buffer copy into their map (RenderMap's copy call hooked)");
    return true;
}
// Receiver marks: registering an object in a cascade's accumulator (BSShaderAccumulator::RegisterObject) ORs the cascade's
// shadow-map bit (accumulator +0x164) into the object's light data ((object +0x128) +0x70, field +0x1C); the lighting pass
// applies only the shadow maps whose bits an object carries. A waiting middle or far cascade skips its cull and its draw
// and repeats those marks for the objects its last cull registered.
using RegisterFn = std::uint64_t (*)(void*, RE::NiAVObject*, std::uint64_t);
std::array<RegisterFn, 2> originalRegister{};
bool markHooks = false;                                                              // the registration hooks are in place
thread_local std::vector<RE::NiPointer<RE::NiAVObject>>* capture = nullptr;          // the cull on this thread records here
// Never destroyed: releasing game objects after the game's own teardown at exit crashes.
auto& receivers = *new std::array<std::vector<RE::NiPointer<RE::NiAVObject>>, maxCascades>();  // guarded by lock
std::uint32_t receiversValid = 0;                                                    // guarded by lock
// Skinned actors drawn into each cascade's last real shadow map, to redraw the cascade if one walks away from the sun
// (whose stale shadow-map depth would otherwise self-shadow its sunlit back).
struct TrackedActor {
    RE::NiPointer<RE::NiAVObject> node;
    Vec3 drawn{};
};
constexpr std::size_t maxTrackedActors = 64;
constexpr float actorAdvanceThreshold = 1.0f;
constexpr double maxActorCheckDistanceSq = 4096.0 * 4096.0;
auto& cascadeActors = *new std::array<std::vector<TrackedActor>, maxCascades>();  // guarded by lock
thread_local std::vector<TrackedActor>* captureActors = nullptr;
// Receiver masks ([Lab] ReceiverMask, counting only): per cascade, where the camera saw receivers in light space as of a
// depth readback 2-3 frames old; a caster that can shade none of them is counted as one a mask would leave out.
std::array<receivers::Mask, maxCascades> masks;
std::uint32_t masksReady = 0;
std::uint64_t lastMaskFrame = 0;
bool probeMasks = false;  // the next mask build logs reference points (set by the report)
// The masks pause where they leave out almost nothing (open country), where building and testing them costs more than
// it saves: every 60 built frames, under 2% of tested casters left out pauses them for 240 frames.
std::uint64_t maskWindowTested = 0, maskWindowLeft = 0;
std::uint32_t maskWindowFrames = 0, maskPause = 0;
thread_local std::uint64_t cullMaskTested = 0, cullMaskRejected = 0, cullMaskApplied = 0;
// For the capture at Present: the frame of the last sun plan that set the cascades' light spaces, and whether the masks
// stay paused past the next few frames.
std::atomic<std::uint64_t> viewsFrame{0};
std::atomic<bool> capturePaused{false};
// Why the receiver capture at Present did not run (diagnostics): off, no views, paused, moving, no renderer, no depth, no
// camera cache entry; the captures that ran; and the render scale changing.
std::array<std::atomic<std::uint64_t>, 9> captureCounts{};
bool gpuBound = false;  // the masks rest while the graphics card sets the pace (BuildMasks)
// [Lab] ProbeColumn/ProbeRow: per cascade, the probe tile's receiver cell and how many left-out casters over it to log.
std::array<std::array<int, 2>, maxCascades> probeCell{};
std::array<int, maxCascades> probeBudget{};
bool masksSafe = false;   // the camera has barely moved since the masks' depth frame: casters may be left out
std::atomic<bool> maskLive{true};  // [Lab] ToggleMask, the menu's hidden-caster culling switch
std::atomic<bool> maskAvailable{false};
std::atomic<bool> cascadesLive{true};  // the menu's staggered cascades switch
// The main camera's pose at each capture, by frame number, to tell how far it moved since the masks' depth frame.
struct Pose {
    std::uint64_t frame{};
    RE::NiPoint3 eye{};
    Vec3 axis{};
};
std::array<Pose, 8> poses{};
std::mutex poseLock;
thread_local int maskCascade = -1;
std::atomic<std::uint64_t> presentCount{0};
std::atomic<std::uint64_t> volumetricFrame{0};  // the last frame the sun drew its volumetric lighting maps
// The light spaces of cascades 1 to 3 as this frame's plan saw them (for the capture at Present), and per captured frame
// (for the masks built from that capture's receiver cells, which used them).
struct FrameViews {
    std::uint64_t frame{};
    std::uint32_t first{1};  // the cascade of the first view (0 with [Lab] MaskNearest)
    std::uint32_t count{};
    std::array<receivers::LightView, receivers::cellCascades> views{};
    std::array<std::array<double, 2>, receivers::cellCascades> air{};  // view depths from, to (none unless to > from)
    // The render scale (dynamic resolution) while the frame's scene draws, read in the plan: upscalers that drive it set it back
    // to 1 before Present. Unsteady: it changed since the last frame, or is out of range.
    float scaleX{1.0f}, scaleY{1.0f};
    bool scaleSteady{true};
};
std::atomic<float> planScale{1.0f}, presentScale{1.0f};  // diagnostics: the last width ratios seen in the plan and at Present
// Volumetric lighting samples cascades 0 to 2 in the air before the first surface, each beyond the split before it
// (ISVolumetricLightingGenerateCS: by the sample's depth against the end split distances; past the third, no shadow).
// While it draws, the air seen in cascade i's range counts as receivers: from the split before the cascade to the one after
// it (the last cascade: out to the far plane). Unreadable splits (not increasing, or not in game units): all the air seen.
std::array<double, 2> AirRange(void* light, std::uint32_t i, std::uint32_t count, bool volumetric) {
    if (!volumetric || i > 2) return {0.0, 0.0};
    const auto& splits = static_cast<RE::BSShadowDirectionalLight*>(light)->GetShadowDirectionalLightRuntimeData();
    const bool last = i + 1 >= count;
    if (i == 0) {
        const double end = last ? 0.0 : splits.endSplitDistances[0];
        const bool validEnd = !last && std::isfinite(end) && end > 1.0;
        return {0.0, validEnd ? 1.1 * end : 1e7};
    }
    const double start = std::min(splits.endSplitDistances[i - 1], splits.startSplitDistances[std::min<std::uint32_t>(i, 2)]),
                 end = last ? 0.0 : splits.endSplitDistances[i];
    const bool valid = std::isfinite(start) && start > 1.0 && (last || (std::isfinite(end) && end > start));
    return {valid ? 0.9 * start : 0.0, valid && !last ? 1.1 * end : 1e7};
}
FrameViews currentViews{};
std::array<FrameViews, 8> viewsAt{};
std::mutex viewsLock;
std::array<std::array<double, 2>, maxCascades> airRange{};  // diagnostics: each mask's last air range
std::atomic<bool> nearAgeLive{true};     // [Lab] ToggleNearAge
std::atomic<bool> innerAgeLive{true};    // [Lab] ToggleInnerAge
std::atomic<bool> marksLive{true};       // [Lab] ToggleMarks
std::atomic<bool> aggressiveLive{false};  // [Lab] ToggleAggressive  // Skyrim VR's early shadow accumulation is on: keep nothing (see CheckGameSettings)
std::atomic<bool> toggleRequested{false};
// The development toggle's windows: frames and time since the last switch.
std::uint64_t windowFrames = 0;
std::chrono::steady_clock::time_point windowStart{};

struct Counters {
    std::uint64_t frames{}, keptNear{}, keptMid{}, keptFar{}, keptEmpty{}, cullsSkipped{}, rendersSkipped{}, foreign{}, resets{};
    std::array<std::uint64_t, static_cast<std::size_t>(CadenceRefusal::Count)> refused{};
    // Diagnostics: CPU time (QPC ticks) of the engine's own cascade work that ran, per cascade: cull, volumetric map, cascade map.
    std::array<std::uint64_t, maxCascades> cullTicks{}, volumetricTicks{}, drawTicks{}, drainTicks{}, markTicks{}, marked{};
    std::array<std::uint64_t, maxCascades> maskTested{}, maskRejected{}, maskBuilt{}, maskApplied{};
    std::uint64_t maskBuildTicks{}, maskPausedFrames{}, maskMovingFrames{}, maskGpuBoundFrames{}, maskPartialFrames{};
} counters;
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
std::atomic<bool> timing{false};
std::chrono::steady_clock::time_point nextReport{};

bool IsSun(void* light) noexcept { return light && *static_cast<std::uintptr_t*>(light) == sunVtable; }
std::uint32_t CascadeCount(void* light) noexcept {
    const auto count = std::min(At<std::uint32_t>(light, lightCount), At<std::uint32_t>(light, lightDescriptorSize));
    return std::min(count, maxCascades);
}
std::uint8_t* Descriptor(void* light, std::uint32_t i) noexcept {
    return At<std::uint8_t*>(light, lightDescriptors) + static_cast<std::size_t>(i) * layout->descriptorStride;
}
int CascadeOf(void* light, const std::uint8_t* descriptor) noexcept {
    const auto* data = At<std::uint8_t*>(light, lightDescriptors);
    if (!data || descriptor < data) return -1;
    const auto offset = static_cast<std::size_t>(descriptor - data);
    if (offset % layout->descriptorStride) return -1;
    const auto i = offset / layout->descriptorStride;
    return i < CascadeCount(light) ? static_cast<int>(i) : -1;
}
void* CameraOf(std::uint8_t* descriptor) noexcept { return At<void*>(descriptor, layout->descriptorCamera); }
void* Camera2Of(std::uint8_t* descriptor) noexcept { return layout->descriptorCamera2 ? At<void*>(descriptor, layout->descriptorCamera2) : nullptr; }
void CopyCamera(std::uint8_t* to, const std::uint8_t* from, bool save) noexcept {
    std::size_t at = 0;
    for (const auto& r : layout->cameraState) {
        if (save) std::memcpy(to + at, from + r.begin, r.end - r.begin);
        else std::memcpy(to + r.begin, from + at, r.end - r.begin);
        at += r.end - r.begin;
    }
}

Vec3 ViewAxis(void* camera) noexcept {  // the first column of the world rotation
    const auto* r = &At<float>(camera, 0x7C);
    return {r[0], r[3], r[6]};
}
// Repeats the receiver marks of cascade i's last cull with this frame's shadow-map bit (written into the accumulator before
// the cull is called). Under lock.
void MarkReceivers(std::uint32_t i, std::uint8_t* descriptor) {
    if (!(receiversValid >> i & 1)) return;
    auto* accumulator = At<std::uint8_t*>(descriptor, layout->descriptorAccumulator);
    if (!accumulator) return;
    // The accumulator's shadow-map count and light bit, and the geometry's shader property: SE/AE +0x160/+0x164 and +0x128;
    // Skyrim VR +0x188/+0x18C and +0x168 (Ghidra Combined: the registration of 0x13087D0).
    const bool vrLayout = layout == &vr;
    const auto shadowMaps = At<std::uint32_t>(accumulator, vrLayout ? 0x188 : 0x160);
    if (shadowMaps == 0 || shadowMaps == 0xFFFF) return;
    const auto bit = At<std::uint32_t>(accumulator, vrLayout ? 0x18C : 0x164);
    const auto propertyOffset = vrLayout ? 0x168u : 0x128u;
    const bool timed = timing.load(std::memory_order_relaxed);
    const auto begin = timed ? Ticks() : 0;
    if (timed) counters.marked[i] += receivers[i].size();
    for (const auto& object : receivers[i]) {
        auto* property = At<std::uint8_t*>(object.get(), propertyOffset);
        if (!property) continue;
        if (auto* lightData = At<std::uint8_t*>(property, 0x70)) At<std::uint32_t>(lightData, 0x1C) |= bit;
    }
    if (timed) counters.markTicks[i] += static_cast<std::uint64_t>(Ticks() - begin);
}
// The cascade cameras' light views from their world-to-clip matrices (NiCamera::worldToCam, column vectors, absolute world
// space; transposed into receivers::Matrix) over clip x/y [-1, 1], lit along each camera's view axis. Under lock.
// Diagnostics for the receiver masks' conventions: the player's position in a cascade's light space read both ways round,
// and the screen-centre tile unprojected to world space (it should land near what the player looks at).
void ProbeMask(const receivers::Grid& grid, const receivers::LightView& lv, std::uint32_t i) {
    const auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) return;
    const auto at = player->GetPosition();
    const auto& m = lv.worldToLight;
    const double rowX = at.x * m[0] + at.y * m[4] + at.z * m[8] + m[12], rowY = at.x * m[1] + at.y * m[5] + at.z * m[9] + m[13];
    const double colX = at.x * m[0] + at.y * m[1] + at.z * m[2] + m[3], colY = at.x * m[4] + at.y * m[5] + at.z * m[6] + m[7];
    std::string centre = "none";
    if (grid.columns && grid.rows && grid.minDepth.size() == static_cast<std::size_t>(grid.columns) * grid.rows) {
        const auto tile = static_cast<std::size_t>(grid.rows / 2) * grid.columns + grid.columns / 2;
        const double d = grid.minDepth[tile];
        const auto& v = grid.inverse;
        const double x = d * v[8] + v[12], y = d * v[9] + v[13], z = d * v[10] + v[14], w = d * v[11] + v[15];
        if (w != 0.0)
            centre = std::format("depth {:.5f} -> world ({:.0f}, {:.0f}, {:.0f})", d, x / w + grid.origin[0], y / w + grid.origin[1],
                                 z / w + grid.origin[2]);
    }
    if (auto* camera = static_cast<RE::NiCamera*>(CameraOf(Descriptor(reinterpret_cast<void*>(planLight), i)))) {
        const auto& w = camera->GetRuntimeData().worldToCam;
        const auto& f = camera->GetRuntimeData2().viewFrustum;
        logger::info("Receiver mask probe: cascade {} frustum l {:.0f} r {:.0f} b {:.0f} t {:.0f} n {:.0f} f {:.0f} ortho {}; player in worldToCam "
                     "({:.3f}, {:.3f}); coverage {}",
                     i, f.fLeft, f.fRight, f.fBottom, f.fTop, f.fNear, f.fFar, f.bOrtho,
                     at.x * w[0][0] + at.y * w[0][1] + at.z * w[0][2] + w[0][3], at.x * w[1][0] + at.y * w[1][1] + at.z * w[1][2] + w[1][3],
                     masks[i].Coverage());
    }
    logger::info("Receiver mask probe: player ({:.0f}, {:.0f}, {:.0f}); cascade {} light x/y as rows ({:.3f}, {:.3f}), as columns ({:.3f}, "
                 "{:.3f}); direction ({:.3f}, {:.3f}, {:.3f}); camera origin ({:.0f}, {:.0f}, {:.0f}); screen centre {}",
                 at.x, at.y, at.z, i, rowX, rowY, colX, colY, lv.direction[0], lv.direction[1], lv.direction[2], grid.origin[0],
                 grid.origin[1], grid.origin[2], centre);
}
// Diagnostics ([Lab] ProbeColumn/ProbeRow): the probe tile's deepest pixel in world space, its cell in cascade i's mask and
// that cell's deepest receiver; the cull then logs up to 8 left-out casters whose tested cells include it.
void ProbeTile(const receivers::Grid& g, std::uint32_t i) {
    const auto& s = GetSettings();
    probeBudget[i] = 0;
    if (s.labProbeColumn < 0 || s.labProbeRow < 0 || static_cast<std::uint32_t>(s.labProbeColumn) >= g.columns ||
        static_cast<std::uint32_t>(s.labProbeRow) >= g.rows)
        return;
    const auto c = static_cast<std::uint32_t>(s.labProbeColumn), r = static_cast<std::uint32_t>(s.labProbeRow);
    const auto tile = static_cast<std::size_t>(r) * g.columns + c;
    const double d = g.minDepth[tile], hi = g.maxDepth[tile];
    const double x = (2.0 * c + 1.0) * g.tileSize / g.width - 1.0, y = 1.0 - (2.0 * r + 1.0) * g.tileSize / g.height;
    const auto& m = g.inverse;
    const double w = x * m[3] + y * m[7] + d * m[11] + m[15];
    if (!(w > 0.0)) return;
    const double p[3] = {(x * m[0] + y * m[4] + d * m[8] + m[12]) / w + g.origin[0], (x * m[1] + y * m[5] + d * m[9] + m[13]) / w + g.origin[1],
                         (x * m[2] + y * m[6] + d * m[10] + m[14]) / w + g.origin[2]};
    int cx = -1, cy = -1;
    double depth = 0.0;
    const bool inside = masks[i].CellOf(p, cx, cy, depth);
    logger::info("Mask probe tile ({}, {}) depth {:.5f}-{:.5f}: cascade {} world ({:.0f}, {:.0f}, {:.0f}), light depth {:.0f}, cell ({}, {}){}, "
                 "deepest there {:.0f}, coverage {}",
                 c, r, d, hi, i, p[0], p[1], p[2], depth, cx, cy, inside ? "" : " outside",
                 inside ? masks[i].Deepest(cx, cy) : 0.0, masks[i].Coverage());
    if (!inside) return;
    probeCell[i] = {cx, cy};
    probeBudget[i] = 8;
}
// A cascade's light space from its camera's frustum and world transform, as its cull and its map see it (NiCamera::
// worldToCam of a shadow camera is not kept current). Gamebryo cameras look down their local x axis with y up and z right;
// an orthographic frustum spans z from left to right and y from bottom to top. The extent is widened by a quarter: more
// receivers count, and casters outside it are kept.
bool CascadeLightView(void* camera, receivers::LightView& lv) {
    const auto& f = static_cast<RE::NiCamera*>(camera)->GetRuntimeData2().viewFrustum;
    if (!f.bOrtho || !(f.fRight > f.fLeft) || !(f.fTop > f.fBottom)) return false;
    const auto* r = &At<float>(camera, 0x7C);
    const auto* t = &At<float>(camera, 0xA0);
    const double dir[3]{r[0], r[3], r[6]}, up[3]{r[1], r[4], r[7]}, right[3]{r[2], r[5], r[8]};
    const double sx = 2.0 / (static_cast<double>(f.fRight) - f.fLeft), cx = 0.5 * (static_cast<double>(f.fRight) + f.fLeft);
    const double sy = 2.0 / (static_cast<double>(f.fTop) - f.fBottom), cy = 0.5 * (static_cast<double>(f.fTop) + f.fBottom);
    const auto dot = [t](const double* a) { return a[0] * t[0] + a[1] * t[1] + a[2] * t[2]; };
    lv.worldToLight = {right[0] * sx, up[0] * sy, dir[0], 0.0, right[1] * sx, up[1] * sy, dir[1], 0.0,
                       right[2] * sx, up[2] * sy, dir[2], 0.0, (-dot(right) - cx) * sx, (-dot(up) - cy) * sy, -dot(dir), 1.0};
    lv.origin = {0.0, 0.0, 0.0};
    lv.direction = {dir[0], dir[1], dir[2]};
    lv.minX = lv.minY = -1.25;
    lv.maxX = lv.maxY = 1.25;
    // The map's depths along the light, from the camera's near to its far plane, with a margin.
    const double at = dot(dir);
    lv.depthMin = at + f.fNear - 64.0;
    lv.depthMax = at + f.fFar + 64.0;
    return lv.depthMax > lv.depthMin;
}
// Diagnostics: the GPU-built mask against the CPU tile build of the same depth, which bounds every pixel's piece and so
// must hold every receiver the pixels hold. A cell the GPU marked deeper than the tiles (or the tiles left empty) is wrong.
void CompareWithTiles(const receivers::Grid& grid, const receivers::LightView& lv, std::uint32_t i, double airFrom, double airTo) {
    receivers::Mask tilesMask;
    tilesMask.Build(grid, lv, airFrom, airTo);
    if (!tilesMask.Ready() || !masks[i].Ready()) return;
    int deeper = 0, outside = 0, both = 0;
    double worst = 0.0;
    for (int cy = 0; cy < receivers::maskSize; ++cy) {
        for (int cx = 0; cx < receivers::maskSize; ++cx) {
            const double g = masks[i].Deepest(cx, cy), t = tilesMask.Deepest(cx, cy);
            if (!std::isfinite(g)) continue;
            if (!std::isfinite(t)) {
                ++outside;
                continue;
            }
            ++both;
            if (g > t + 1.0) {
                ++deeper;
                worst = std::max(worst, g - t);
            }
        }
    }
    logger::info("Receiver cells (GPU) vs tiles (CPU), cascade {}: coverage {} vs {}; cells in both {}, GPU deeper {} (worst {:.0f}), "
                 "GPU only {}",
                 i, masks[i].Coverage(), tilesMask.Coverage(), both, deeper, worst, outside);
}
// How far the depth's surfaces reach across and down the view, in tiles (diagnostics), and whether the depth spans the whole
// view: its bottom edge holds the ground in normal play. All sky there means the frame was drawn into part of the depth only,
// or not into it at all by Present (an upscaler rendering a smaller frame or clearing the depth, a renderer replacing it); a
// view of nothing but sky is rare and only costs the masks for that frame.
std::atomic<std::uint32_t> depthReachColumns{}, depthReachRows{}, depthColumns{}, depthRows{};
// Open Shaders' and Bottled Shaders' reversed depth (near 1, far 0) reverses the camera's view-projection with it: along
// the view, its device depth falls with distance instead of rising. m: row vectors, as the camera cache holds it.
bool ReversedDepth(const float m[16]) noexcept {
    const double fx = m[3], fy = m[7], fz = m[11], fw = m[15];
    const double length = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (!(length > 0.0)) return false;
    const auto depthAt = [&](double viewDepth) {
        const double s = (viewDepth - fw) / (length * length);
        return (fx * s * m[2] + fy * s * m[6] + fz * s * m[10] + m[14]) / viewDepth;
    };
    return depthAt(100000.0) < depthAt(1000.0);
}
void BuildMasks(std::uint32_t count) {
    const auto clearMasks = [&] {
        masksReady = 0;
        masksSafe = false;
        lastMaskFrame = 0;
    };
    // The rest and the pause are decided every frame before anything else: while either holds, nothing is captured, so
    // waiting for a fresh capture first would never end them.
    // The masks cost the graphics card ~0.2 ms a frame and the processor a little; they pay where the processor sets the
    // pace. While the processor waits in Present for more than 15% of the frame (the graphics card sets the pace), they rest
    // and nothing is captured; below 10% they work again.
    if (const double wait = frames::WaitShare(); wait >= 0.0) gpuBound = gpuBound ? wait > 0.10 : wait > 0.15;
    if (gpuBound && GetSettings().receiverMask == 2) {
        clearMasks();
        ++counters.maskGpuBoundFrames;
        capturePaused.store(true, std::memory_order_relaxed);
        return;
    }
    capturePaused.store(maskPause > 3, std::memory_order_relaxed);
    if (maskPause) {
        clearMasks();
        --maskPause;
        ++counters.maskPausedFrames;
        return;
    }
    const auto latestFrame = receivers::LatestFrame();
    const auto now = presentCount.load(std::memory_order_relaxed);
    if (!latestFrame || latestFrame + 3 < now) {
        clearMasks();
        return;
    }
    masksSafe = false;
    if (const auto* camera = RE::Main::WorldRootCamera()) {
        Pose then{};
        {
            std::scoped_lock guard(poseLock);
            then = poses[latestFrame % poses.size()];
        }
        const auto eye = camera->world.translate;
        const auto axis = ViewAxis(const_cast<RE::NiCamera*>(camera));
        const double dx = static_cast<double>(eye.x) - then.eye.x, dy = static_cast<double>(eye.y) - then.eye.y,
                     dz = static_cast<double>(eye.z) - then.eye.z;
        const double turned = static_cast<double>(axis.x * then.axis.x + axis.y * then.axis.y + axis.z * then.axis.z);
        masksSafe = then.frame == latestFrame && dx * dx + dy * dy + dz * dz <= 64.0 && turned >= 0.99996;  // 8 units, half a degree
    }
    // While the camera moves nothing is left out: skip copying the grid or building masks.
    if (!masksSafe && GetSettings().receiverMask == 2) {
        clearMasks();
        ++counters.maskMovingFrames;
        return;
    }
    const bool probing = probeMasks;
    if (latestFrame == lastMaskFrame && masksReady && !probing) {
        if (++maskWindowFrames >= 60) {
            if (maskWindowTested && maskWindowLeft * 50 < maskWindowTested) maskPause = 240;
            maskWindowFrames = 0;
            maskWindowTested = maskWindowLeft = 0;
        }
        return;
    }
    static receivers::Grid grid;
    const bool needTiles = probing || !GetSettings().labGpuAir;
    if (!receivers::Latest(grid, needTiles) || grid.frame + 3 < now) {
        clearMasks();
        return;
    }
    if (grid.frame != latestFrame) {  // a newer frame published between LatestFrame() and Latest(): re-check camera motion
        masksSafe = false;
        if (const auto* camera = RE::Main::WorldRootCamera()) {
            Pose then{};
            {
                std::scoped_lock guard(poseLock);
                then = poses[grid.frame % poses.size()];
            }
            const auto eye = camera->world.translate;
            const auto axis = ViewAxis(const_cast<RE::NiCamera*>(camera));
            const double dx = static_cast<double>(eye.x) - then.eye.x, dy = static_cast<double>(eye.y) - then.eye.y,
                         dz = static_cast<double>(eye.z) - then.eye.z;
            const double turned = static_cast<double>(axis.x * then.axis.x + axis.y * then.axis.y + axis.z * then.axis.z);
            masksSafe = then.frame == grid.frame && dx * dx + dy * dy + dz * dz <= 64.0 && turned >= 0.99996;
        }
        if (!masksSafe && GetSettings().receiverMask == 2) {
            clearMasks();
            ++counters.maskMovingFrames;
            return;
        }
    }
    depthReachColumns.store(grid.reachColumns, std::memory_order_relaxed);
    depthReachRows.store(grid.reachRows, std::memory_order_relaxed);
    depthColumns.store(grid.columns, std::memory_order_relaxed);
    depthRows.store(grid.rows, std::memory_order_relaxed);
    if (!grid.bottomSpans) {
        clearMasks();
        ++counters.maskPartialFrames;
        return;
    }
    if (++maskWindowFrames >= 60) {
        if (maskWindowTested && maskWindowLeft * 50 < maskWindowTested) maskPause = 240;
        maskWindowFrames = 0;
        maskWindowTested = maskWindowLeft = 0;
    }
    masksReady = 0;
    lastMaskFrame = 0;
    const bool timedBuild = timing.load(std::memory_order_relaxed);
    const auto buildBegin = timedBuild ? Ticks() : 0;
    // Volumetric lighting samples cascades 0 to 2 in the air before the first surface, each beyond the split before it
    // (ISVolumetricLightingGenerateCS: by the sample's depth against the end split distances; past the third, no shadow).
    // While it draws, the air seen in those cascades' ranges counts as receivers.
    FrameViews then{};
    {
        std::scoped_lock guard(viewsLock);
        then = viewsAt[grid.frame % viewsAt.size()];
    }
    if (then.frame != grid.frame || !grid.cellCount) {
        if (timedBuild) counters.maskBuildTicks += static_cast<std::uint64_t>(Ticks() - buildBegin);
        return;
    }
    if (!grid.cellsHaveAir && !needTiles) receivers::Latest(grid, true);  // air shader failed or unavailable: fetch tiles for CPU air
    for (std::uint32_t i = then.first; i < count && i < maxCascades; ++i) {
        const auto k = i - then.first;
        if (k >= then.count || k >= grid.cellCount) break;
        const auto& lv = then.views[k];
        const double airFrom = then.air[k][0], airTo = then.air[k][1];
        airRange[i] = {airFrom, airTo};
        masks[i].BuildFromCells(grid.cells[k], lv);
        if (!grid.cellsHaveAir) masks[i].AddAir(grid, airFrom, airTo);
        if (probing) {
            ProbeMask(grid, lv, i);
            ProbeTile(grid, i);
            CompareWithTiles(grid, lv, i, airFrom, airTo);
        }
        if (masks[i].Ready()) {
            masksReady |= 1u << i;
            ++counters.maskBuilt[i];
        }
    }
    if (masksReady) lastMaskFrame = grid.frame;
    if (probing) probeMasks = false;
    if (timedBuild) counters.maskBuildTicks += static_cast<std::uint64_t>(Ticks() - buildBegin);
}
void ResetLocked() {
    cadence.Reset();
    for (auto& r : receivers) r.clear();
    for (auto& a : cascadeActors) a.clear();
    receiversValid = 0;
    masksReady = 0;
    masksSafe = false;
    lastMaskFrame = 0;
    for (auto& s : snapshots) s.valid = false;
    planned = false;
    kept = 0;
    culled = 0;
    ++counters.resets;
}
RE::NiAVObject* ActorRoot(RE::NiAVObject* object) noexcept {
    auto* geo = object->AsGeometry();
    if (!geo || !geo->GetGeometryRuntimeData().skinInstance) return nullptr;
    RE::NiAVObject* cur = object->parent;
    for (int depth = 0; cur && depth < 4; ++depth, cur = cur->parent)
        if (cur->AsFadeNode()) return cur;
    return object->parent ? object->parent : object;
}
void TrackActor(RE::NiAVObject* object) {
    if (!captureActors || !object || captureActors->size() >= maxTrackedActors) return;
    auto* root = ActorRoot(object);
    if (!root) return;
    if (!captureActors->empty() && captureActors->back().node.get() == root) return;
    for (const auto& entry : *captureActors)
        if (entry.node.get() == root) return;
    const auto& t = root->world.translate;
    captureActors->push_back({RE::NiPointer<RE::NiAVObject>(root), {t.x, t.y, t.z}});
}
std::uint32_t ActorRecededMask(std::uint32_t count) noexcept {
    if (!GetSettings().redrawMovingActors || !Finite(view.eye)) return 0;
    std::uint32_t mask = 0;
    for (std::uint32_t i = 0; i < count && i < maxCascades; ++i) {
        if (!snapshots[i].valid || cascadeActors[i].empty()) continue;
        for (const auto& actor : cascadeActors[i]) {
            auto* node = actor.node.get();
            if (!node || !node->parent || node->GetAppCulled()) continue;
            const auto& t = node->world.translate;
            const Vec3 now{t.x, t.y, t.z};
            if (DistanceSquared(view.eye, now) > maxActorCheckDistanceSq) continue;
            if (ActorReceded(actor.drawn, now, view.sun[i], actorAdvanceThreshold)) {
                mask |= 1u << i;
                break;
            }
        }
    }
    return mask;
}
std::array<std::uintptr_t, 4> EyeStorage(void* camera) noexcept {
    return {At<std::uintptr_t>(camera, vrFrustumBuffer), At<std::uintptr_t>(camera, vrEyeFrusta), At<std::uintptr_t>(camera, vrEyePositions),
            At<std::uintptr_t>(camera, vrEyeRotations)};
}
std::array<std::uint32_t, 3> EyeCounts(void* camera) noexcept {
    return {At<std::uint32_t>(camera, vrEyeFrusta + 0x10), At<std::uint32_t>(camera, vrEyePositions + 0x10), At<std::uint32_t>(camera, vrEyeRotations + 0x10)};
}
VrEyes SaveEyes(void* camera) noexcept {
    VrEyes e;
    if (!camera) return e;
    e.storage = EyeStorage(camera);
    e.counts = EyeCounts(camera);
    const auto& [buffer, frusta, positions, rotations] = e.storage;
    const auto& [nFrusta, nPositions, nRotations] = e.counts;
    if (!buffer || !frusta || nFrusta < 1 || nFrusta > 2 || nPositions > 2 || nRotations > 2 || (nPositions && !positions) || (nRotations && !rotations))
        return e;
    std::memcpy(e.buffer.data(), reinterpret_cast<const void*>(buffer), frustumBytes);
    std::memcpy(e.frusta.data(), reinterpret_cast<const void*>(frusta), nFrusta * frustumBytes);
    if (nPositions) std::memcpy(e.positions.data(), reinterpret_cast<const void*>(positions), nPositions * positionBytes);
    if (nRotations) std::memcpy(e.rotations.data(), reinterpret_cast<const void*>(rotations), nRotations * rotationBytes);
    e.valid = true;
    return e;
}
// The camera still holds the same eye storage as when it was saved (a load or a rebuilt camera gives new arrays).
bool EyesMatch(void* camera, const VrEyes& e) noexcept { return camera && e.valid && EyeStorage(camera) == e.storage && EyeCounts(camera) == e.counts; }
void RestoreEyes(const VrEyes& e) noexcept {  // into the storage EyesMatch checked
    std::memcpy(reinterpret_cast<void*>(e.storage[0]), e.buffer.data(), frustumBytes);
    std::memcpy(reinterpret_cast<void*>(e.storage[1]), e.frusta.data(), e.counts[0] * frustumBytes);
    if (e.counts[1]) std::memcpy(reinterpret_cast<void*>(e.storage[2]), e.positions.data(), e.counts[1] * positionBytes);
    if (e.counts[2]) std::memcpy(reinterpret_cast<void*>(e.storage[3]), e.rotations.data(), e.counts[2] * rotationBytes);
}

void Save(void* light, std::uint32_t i) {
    auto* descriptor = Descriptor(light, i);
    auto* camera = CameraOf(descriptor);
    auto* camera2 = Camera2Of(descriptor);
    auto& s = snapshots[i];
    s.valid = camera != nullptr;
    s.camera = reinterpret_cast<std::uintptr_t>(camera);
    s.camera2 = reinterpret_cast<std::uintptr_t>(camera2);
    if (!camera) return;
    std::size_t at = 0;
    for (const auto& r : layout->descriptorState) {
        std::memcpy(s.descriptor.data() + at, descriptor + r.begin, r.end - r.begin);
        at += r.end - r.begin;
    }
    CopyCamera(s.cameraBytes.data(), static_cast<const std::uint8_t*>(camera), true);
    if (camera2) CopyCamera(s.camera2Bytes.data(), static_cast<const std::uint8_t*>(camera2), true);
    if (layout == &vr) {  // a VR camera is kept only together with its eye frusta, positions and rotations
        s.eyes = SaveEyes(camera);
        s.eyes2 = camera2 ? SaveEyes(camera2) : VrEyes{};
        s.valid = s.eyes.valid && (!camera2 || s.eyes2.valid);
    }
}
// Skyrim VR, before a kept cascade's drained render: its cameras as they drew the kept map, eye data included. The cull
// before it ran with this frame's cameras, so the cascade's receivers are this frame's. False when a camera's eye storage
// changed: the cascade then draws.
bool RestoreVrCameras(void* light, std::uint32_t i) {
    auto* descriptor = Descriptor(light, i);
    auto* camera = CameraOf(descriptor);
    auto* camera2 = Camera2Of(descriptor);
    const auto& s = snapshots[i];
    if (!camera || reinterpret_cast<std::uintptr_t>(camera) != s.camera || reinterpret_cast<std::uintptr_t>(camera2) != s.camera2 || !EyesMatch(camera, s.eyes) ||
        (camera2 && !EyesMatch(camera2, s.eyes2)))
        return false;
    CopyCamera(static_cast<std::uint8_t*>(camera), s.cameraBytes.data(), false);
    RestoreEyes(s.eyes);
    if (camera2) {
        CopyCamera(static_cast<std::uint8_t*>(camera2), s.camera2Bytes.data(), false);
        RestoreEyes(s.eyes2);
    }
    return true;
}
// The kept matrix, clip planes, units per texel and port, written back after a drained render recomputed them.
void RestoreDescriptor(void* light, std::uint32_t i) {
    auto* descriptor = Descriptor(light, i);
    const auto& s = snapshots[i];
    std::size_t at = 0;
    for (const auto& r : layout->descriptorState) {
        std::memcpy(descriptor + r.begin, s.descriptor.data() + at, r.end - r.begin);
        at += r.end - r.begin;
    }
}
void Restore(void* light, std::uint32_t i) {
    auto* descriptor = Descriptor(light, i);
    auto* camera = CameraOf(descriptor);
    auto* camera2 = Camera2Of(descriptor);
    const auto& s = snapshots[i];
    std::size_t at = 0;
    for (const auto& r : layout->descriptorState) {
        std::memcpy(descriptor + r.begin, s.descriptor.data() + at, r.end - r.begin);
        at += r.end - r.begin;
    }
    CopyCamera(static_cast<std::uint8_t*>(camera), s.cameraBytes.data(), false);
    if (camera2 && reinterpret_cast<std::uintptr_t>(camera2) == s.camera2) CopyCamera(static_cast<std::uint8_t*>(camera2), s.camera2Bytes.data(), false);
}

// Skyrim VR: the live-tracked headset node (PlayerCharacter VR node data, HmdNode): its world rotation and position follow
// the head, which the world camera's own transform does not.
void HeadView(std::array<float, 9>& rotation, Vec3& eye) {
    auto* player = RE::PlayerCharacter::GetSingleton();
    const auto* nodes = player ? player->GetVRNodeData() : nullptr;
    const RE::NiAVObject* head = nodes ? nodes->HmdNode.get() : nullptr;
    if (!head) return;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(head);
    std::array<float, 9> r{};
    Vec3 p{};
    std::memcpy(r.data(), bytes + 0x7C, sizeof(r));
    std::memcpy(&p, bytes + 0xA0, sizeof(p));
    for (const float v : r)
        if (!std::isfinite(v)) return;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    rotation = r;
    eye = p;
}

// Diagnostics on VR: the yaw the cascade plan used, and the world camera's and the headset node's own yaw right now.
std::string VrViewNote() {
    const auto yaw = [](const std::uint8_t* object) {
        float r[9]{};
        std::memcpy(r, object + 0x7C, sizeof(r));
        return std::atan2(r[1], r[0]) * 57.29578f;
    };
    float camera = NAN, head = NAN;
    if (const auto* c = RE::Main::WorldRootCamera()) camera = yaw(reinterpret_cast<const std::uint8_t*>(c));
    if (auto* player = RE::PlayerCharacter::GetSingleton())
        if (const auto* nodes = player->GetVRNodeData(); nodes && nodes->HmdNode) head = yaw(reinterpret_cast<const std::uint8_t*>(nodes->HmdNode.get()));
    return std::format("; VR copies while draining {}, left out {}; plan yaw {:.1f}, world camera yaw {:.1f}, headset yaw {:.1f} deg", vrCopiesSeen.exchange(0), vrCopiesSkipped.exchange(0),
                       std::atan2(view.rotation[1], view.rotation[0]) * 57.29578f, camera, head);
}

void BuildView(void* light, std::uint32_t count) {
    view = {};
    viewInterior = false;
    view.light = reinterpret_cast<std::uintptr_t>(light);
    view.count = count;
    view.frameMs = frameMs;
    if (const auto* camera = RE::Main::WorldRootCamera()) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(camera);
        std::memcpy(view.rotation.data(), bytes + 0x7C, sizeof(view.rotation));
        std::memcpy(&view.eye, bytes + 0xA0, sizeof(view.eye));
        std::memcpy(view.frustum.data(), bytes + layout->cameraFrustum, sizeof(view.frustum));
        view.orthographic = bytes[layout->cameraFrustum + 0x18] != 0;
        // Skyrim VR: the world camera's own transform does not follow the headset (2026-11-29 lab: its yaw stayed put while
        // the view swung), the headset node does, so turning or moving the head counts as a turn or a move.
        if (layout == &vr && GetSettings().labVrEyeView) HeadView(view.rotation, view.eye);
    } else {
        view.eye = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    }
    if (const auto* player = RE::PlayerCharacter::GetSingleton()) {
        const auto* cell = player->GetParentCell();
        viewInterior = cell && cell->IsInteriorCell();
        view.cell = viewInterior ? reinterpret_cast<std::uintptr_t>(cell) : reinterpret_cast<std::uintptr_t>(player->GetWorldspace());
    }
    // Mods such as Shadow Boost change the shadow distance at run time; the last cascade ends there.
    static RE::Setting* const shadowDistance = [] {
        auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
        auto* settings = RE::INISettingCollection::GetSingleton();
        RE::Setting* found = prefs ? prefs->GetSetting("fShadowDistance:Display") : nullptr;
        return found ? found : settings ? settings->GetSetting("fShadowDistance:Display") : nullptr;
    }();
    view.shadowDistance = shadowDistance ? shadowDistance->GetFloat() : 0.0f;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* descriptor = Descriptor(light, i);
        auto* camera = CameraOf(descriptor);
        view.cameras[i] = reinterpret_cast<std::uintptr_t>(camera);
        view.accumulators[i] = At<std::uintptr_t>(descriptor, layout->descriptorAccumulator);
        view.slots[i] = static_cast<std::uint64_t>(static_cast<std::uint32_t>(At<std::int32_t>(descriptor, layout->descriptorTarget))) << 32 |
                        At<std::uint32_t>(descriptor, layout->descriptorSlice);
        view.sun[i] = camera ? ViewAxis(camera) : Vec3{std::numeric_limits<float>::quiet_NaN(), 0, 0};
        view.splitEnds[i] = i < 3 ? At<float>(light, layout->lightSplitEnds + i * 4) : view.shadowDistance;
    }
}

// [Lab] GpuTimer: the GPU means of the window that just ended, for the toggle's log line.
std::string GpuWindowText() {
    const auto t = gpu::Take();
    if (!GetSettings().labGpuTimer || !t.frames) return {};
    return std::format("; GPU: busy {:.3f} ms/frame, shadow maps {:.3f} ms/frame (lamps {:.3f}, {:.1f} lamp maps), {:.3f} ms from frame to frame ({} frames{})",
                       t.busyMs, t.shadowMs, t.lampMs, t.lampMaps, t.frameMs, t.frames, t.untimedMaps ? std::format(", {} maps on another thread", t.untimedMaps) : std::string{});
}
void ApplyToggle(std::chrono::steady_clock::time_point now) {
    ++windowFrames;
    if (!toggleRequested.exchange(false)) return;
    const bool was = liveEnabled.load();
    const double seconds = windowStart.time_since_epoch().count() ? std::chrono::duration<double>(now - windowStart).count() : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: staggered cascades {} after a window with them {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS){}",
                     was ? "off" : "on", was ? "on" : "off", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds,
                     GpuWindowText());
    else {
        gpu::Take();  // the frames before the first window (menus, loading) are not part of any window
        logger::info("Development toggle: staggered cascades {}", was ? "off" : "on");
    }
    liveEnabled.store(!was);
    receiversValid = 0;
    windowFrames = 0;
    windowStart = now;
}

void Report(const Settings& s) {
    const auto now = std::chrono::steady_clock::now();
    if (!s.diagnostics || now < nextReport) return;
    if (nextReport.time_since_epoch().count()) {
        auto& c = counters;
        std::string refused;
        for (std::size_t r = 0; r < c.refused.size(); ++r)
            if (c.refused[r]) refused += std::format(" {} {}", refusalNames[r], c.refused[r]);
        logger::info("Cascades over {} frames: kept near {} mid {} far {} empty {}; culls skipped {}, renders skipped {}; refused:{}; "
                     "foreign sun-map draws {}, resets {}; {} cascades, {:.2f} ms/frame{}",
                     c.frames, c.keptNear, c.keptMid, c.keptFar, c.keptEmpty, c.cullsSkipped, c.rendersSkipped, refused.empty() ? " none" : refused,
                     c.foreign, c.resets, view.count, frameMs,
                     layout == &vr ? VrViewNote() : std::string{});
        if (c.frames) {
            std::string costs;
            for (std::uint32_t i = 0; i < view.count; ++i)
                costs += std::format("{}cascade {}: cull {:.3f} volumetric {:.3f} draw {:.3f} waiting draw {:.3f} marks {:.3f} ({} objects)",
                                     i ? "; " : "", i, TickMs(c.cullTicks[i]) / c.frames, TickMs(c.volumetricTicks[i]) / c.frames,
                                     TickMs(c.drawTicks[i]) / c.frames, TickMs(c.drainTicks[i]) / c.frames, TickMs(c.markTicks[i]) / c.frames,
                                     c.marked[i] / c.frames);
            logger::info("Cascade work that ran, CPU ms per frame: {}", costs);
            if (GetSettings().receiverMask) {
                std::string mask;
                for (std::uint32_t i = 0; i < view.count; ++i)
                    mask += std::format("{}cascade {}: built {} of {} frames, casters tested {} would leave out {} ({:.1f}%), left out {}, air {:.0f}-{:.0f}",
                                        i ? "; " : "", i, c.maskBuilt[i], c.frames, c.maskTested[i], c.maskRejected[i],
                                        c.maskTested[i] ? 100.0 * static_cast<double>(c.maskRejected[i]) / static_cast<double>(c.maskTested[i]) : 0.0,
                                        c.maskApplied[i], airRange[i][0], airRange[i][1]);
                if (auto* sunLight = reinterpret_cast<RE::BSShadowDirectionalLight*>(planLight)) {
                    const auto& sp = sunLight->GetShadowDirectionalLightRuntimeData();
                    const auto vf = volumetricFrame.load(std::memory_order_relaxed);
                    mask += std::format("; volumetric lighting {}; split distances start {:.0f} {:.0f} {:.0f} end {:.0f} {:.0f} {:.0f}",
                                        vf != 0 && vf + 30 >= presentCount.load(std::memory_order_relaxed) ? "drawn" : "not drawn", sp.startSplitDistances[0],
                                        sp.startSplitDistances[1], sp.startSplitDistances[2], sp.endSplitDistances[0], sp.endSplitDistances[1],
                                        sp.endSplitDistances[2]);
                }
                mask += std::format("; depth reaches {} of {} tile columns and {} of {} rows, partial {} frames", depthReachColumns.load(),
                                    depthColumns.load(), depthReachRows.load(), depthRows.load(), c.maskPartialFrames);
                mask += std::format("; build {:.3f} ms/frame, paused {}, graphics card setting the pace {} and camera moving {} of {} frames (Present "
                                    "wait {:.0f}%); captures {}, skipped: off {} no views {} paused {} moving {} no renderer {} no depth {} "
                                    "no camera data {} render scale changing {} (width scale {:.3f} while drawing, {:.3f} at Present)",
                                    TickMs(c.maskBuildTicks) / c.frames, c.maskPausedFrames, c.maskGpuBoundFrames, c.maskMovingFrames, c.frames,
                                    100.0 * std::max(frames::WaitShare(), 0.0), captureCounts[7].exchange(0), captureCounts[0].exchange(0),
                                    captureCounts[1].exchange(0), captureCounts[2].exchange(0), captureCounts[3].exchange(0),
                                    captureCounts[4].exchange(0), captureCounts[5].exchange(0), captureCounts[6].exchange(0), captureCounts[8].exchange(0),
                                    planScale.load(), presentScale.load());
                double tileMs = 0.0, cellMs = 0.0, airMs = 0.0;
                std::uint32_t captures = 0;
                receivers::TakeGpuTimes(tileMs, cellMs, airMs, captures);
                mask += std::format("; GPU per capture: tiles {:.3f} ms, cells {:.3f} ms{}, air {:.3f} ms ({} captures timed)", tileMs, cellMs,
                                    GetSettings().labCellsDirect ? " (direct)" : "", airMs, captures);
                if (const auto f = receivers::TakeFailures(); f[0] + f[1] + f[2] + f[3] + f[4])
                    mask += std::format("; captures given up: no device {}, matrix {}, depth unreadable {}, depth bound {}, buffers {}", f[0], f[1],
                                        f[2], f[3], f[4]);
                logger::info("Receiver masks: {}", mask);
                probeMasks = true;
            }
        }
        lamps::ReportCensus(s.reportSeconds);
        c = {};
    }
    nextReport = now + std::chrono::seconds(s.reportSeconds);
}

// At the sun's first cascade cull, once per Accumulate: after UpdateCamera fitted this frame's cameras, before any cascade
// culls.
void PlanLocked(void* light) {
    const auto& s = GetSettings();
    const auto now = std::chrono::steady_clock::now();
    const bool gap = lastPlan.time_since_epoch().count() == 0 || now - lastPlan > 250ms;
    if (!gap) {
        const float ms = std::chrono::duration<float, std::milli>(now - lastPlan).count();
        frameMs = frameMs > 0.0f ? frameMs + (ms - frameMs) * 0.1f : ms;
    }
    lastPlan = now;
    planThread = GetCurrentThreadId();
    if (gap || reinterpret_cast<std::uintptr_t>(light) != planLight) ResetLocked();
    planLight = reinterpret_cast<std::uintptr_t>(light);
    planned = true;
    kept = 0;
    culled = 0;
    ++counters.frames;
    ApplyToggle(now);
    Report(s);

    const auto count = CascadeCount(light);
    BuildView(light, count);
    // Community Shaders and ENB rebuild the depth and lighting passes, and Skyrim Upscaler draws the frame into the depth
    // its own way: the masks stay off beside them until tested there. [Lab] ReceiverMask forces them on, for testing.
    static const bool masksBlocked = [] {
        const auto d3d11 = GetModuleHandleW(L"d3d11.dll");
        const bool cs = GetModuleHandleW(L"CommunityShaders.dll") != nullptr, enb = d3d11 && GetProcAddress(d3d11, "ENBGetSDKVersion");
        const bool upscaler = GetModuleHandleW(L"SkyrimUpscaler.dll") != nullptr;
        if (!cs && !enb && !upscaler) return false;
        const bool forced = GetSettings().labReceiverMask != 0;
        logger::info("Receiver masks {} beside {}", forced ? "forced on ([Lab] ReceiverMask)" : "off",
                     cs ? "Community Shaders" : enb ? "ENB" : "Skyrim Upscaler");
        return !forced;
    }();
    maskAvailable.store(s.receiverMask == 2 && !masksBlocked, std::memory_order_relaxed);
    if (s.receiverMask && !masksBlocked && !frames::Installed()) frames::Install();
    if (s.receiverMask && !masksBlocked && liveEnabled && maskLive.load(std::memory_order_relaxed)) {
        FrameViews views{};
        views.first = s.labMaskNearest ? 0u : 1u;
        const auto vf = volumetricFrame.load(std::memory_order_relaxed);
        const bool volActive = vf != 0 && vf + 30 >= presentCount.load(std::memory_order_relaxed);
        for (std::uint32_t i = views.first; i < count && i < maxCascades && views.count < receivers::cellCascades; ++i) {
            auto* camera = CameraOf(Descriptor(light, i));
            if (!camera || !CascadeLightView(camera, views.views[views.count])) break;
            views.air[views.count] = AirRange(light, i, count, volActive);
            ++views.count;
        }
        if (const auto* state = RE::BSGraphics::State::GetSingleton()) {
            const auto& runtime = state->GetRuntimeData();
            views.scaleX = runtime.dynamicResolutionWidthRatio;
            views.scaleY = runtime.dynamicResolutionHeightRatio;
            views.scaleSteady = views.scaleX > 0.0f && views.scaleX <= 1.0f && views.scaleY > 0.0f && views.scaleY <= 1.0f &&
                                views.scaleX == runtime.dynamicResolutionPreviousWidthRatio && views.scaleY == runtime.dynamicResolutionPreviousHeightRatio;
            planScale.store(views.scaleX, std::memory_order_relaxed);
        }
        {
            std::scoped_lock guard(viewsLock);
            currentViews = views;
            viewsFrame.store(presentCount.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        BuildMasks(count);
    } else {
        masksReady = 0;
        masksSafe = false;
        lastMaskFrame = 0;
        std::scoped_lock guard(viewsLock);
        currentViews.count = 0;
    }
    drainMode = vrAccumulateFirst && vrDrain && !s.labVrSkip;
    drainMask = drainMode ? ~0u : 0u;
    // Interiors draw every cascade every frame. Renderers that light caves with the sun (Community Shaders' Interior Sun)
    // change the sun's cull list from frame to frame, so a kept cascade's receivers go stale; the gain indoors is small.
    if (!liveEnabled || !cascadesLive.load(std::memory_order_relaxed) || threadsDiffer || (vrAccumulateFirst && !s.labVrSkip) ||
        (viewInterior && !s.labInteriorCadence)) {
        cadence.Plan(s.cadence, view);  // keeps its frame count and cascade count current
        cadence.TakeRefusals();
        cadence.Forget(~0u);
        return;
    }
    auto rules = s.labToggleAggressive && aggressiveLive.load(std::memory_order_relaxed) ? s.cadenceAggressive : s.cadence;
    if (s.labToggleNearAge)
        rules.nearMaxAgeMs = nearAgeLive.load(std::memory_order_relaxed) ? (rules.nearMaxAgeMs > 0.0f ? rules.nearMaxAgeMs : 17.0f) : 0.0f;
    if (s.labToggleInnerAge)
        rules.innerMaxAgeMs = innerAgeLive.load(std::memory_order_relaxed) ? (rules.innerMaxAgeMs > 0.0f ? rules.innerMaxAgeMs : 25.0f) : 0.0f;
    if (s.smoothPacing) rules = SmoothPacing(rules);
    if (s.crunchyBiscuit007) rules = CrunchyBiscuit007(rules);
    // A waiting cascade still gathers its casters every frame and runs the game's draw with nothing drawn. The gather also
    // marks the objects that receive the cascade's shadow; a cascade whose gather is left out loses its shadow on them for
    // that frame wherever no other gathered cascade covers them. Without the pass-draw hooks no cascade waits.
    if (!drainMode && !(flatDrain || vrDrain)) {
        cadence.Plan(s.cadence, view);
        cadence.TakeRefusals();
        cadence.Forget(~0u);
        return;
    }
    drainMask = ~0u;
    view.actorRecededMask = ActorRecededMask(count);
    auto keep = cadence.Plan(rules, view);
    std::uint32_t empty = 0;
    if (s.skipEmptyCascades) {
        empty = cadence.StillValid(rules, view, EmptyCascades(view.splitEnds, count)) & ~keep;
        keep |= empty;
    }
    keep &= ~compat::ForeignCascades();
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!(keep >> i & 1)) continue;
        if (!snapshots[i].valid || snapshots[i].camera != view.cameras[i] ||
            snapshots[i].camera2 != reinterpret_cast<std::uintptr_t>(Camera2Of(Descriptor(light, i)))) {
            keep &= ~(1u << i);
            continue;
        }
        // Skyrim VR: the kept cascade culls with this frame's cameras, and its cameras, eye data included, are restored
        // just before its drained render. A plan-time restore of the camera object alone left this frame's frustum in the
        // eye arrays under the kept transform: a camera that matched neither frame.
        if (layout == &vr) {
            auto* descriptor = Descriptor(light, i);
            auto* camera2 = Camera2Of(descriptor);
            if (!EyesMatch(CameraOf(descriptor), snapshots[i].eyes) || (camera2 && !EyesMatch(camera2, snapshots[i].eyes2))) keep &= ~(1u << i);
            continue;
        }
        Restore(light, i);
    }
    // The middle and far cascades skip their cull when their last cull's receivers are recorded; the nearest and inner
    // ones always gather (skipping the gather this close to the player coincided with two crashes in testing).
    if ((markHooks || (vrAccumulateFirst && s.labVrSkip)) && !drainMode && marksLive.load(std::memory_order_relaxed)) {
        for (std::uint32_t c = count >= 3 ? count - 2 : 1; c < count; ++c)
            if (receiversValid >> c & 1) drainMask &= ~(1u << c);
    }
    kept = keep;
    if (s.diagnostics) {
        const auto why = cadence.TakeRefusals();
        for (std::size_t r = 0; r < why.size(); ++r) counters.refused[r] += why[r];
        for (std::uint32_t i = 0; i < count; ++i) {
            if (!(keep >> i & 1)) continue;
            if (empty >> i & 1) ++counters.keptEmpty;
            else if (i == 0) ++counters.keptNear;
            else if (i + 1 == count) ++counters.keptFar;
            else ++counters.keptMid;
        }
    } else {
        cadence.TakeRefusals();
    }
}

void ReleaseSceneAccum(void* light) {
    auto& data = At<RE::NiPointer<RE::NiObject>*>(light, layout->lightSceneAccum);
    auto& size = At<std::uint32_t>(light, layout->lightSceneAccum + 0x10);
    if (!data) return;
    for (std::uint32_t k = 0; k < size; ++k) data[k].reset();
    size = 0;
}

// Once per launch, the first time a hook sees the sun (shows in the log that the hooks are reached in the world).
void FirstCall(std::atomic<bool>& seen, const char* what, int cascade) {
    if (!seen.load(std::memory_order_relaxed) && !seen.exchange(true)) logger::info("{}: first sun call (cascade {})", what, cascade);
}
std::atomic<bool> cullSeen{false}, renderSeen{false};

void CullThunk(void* light, std::uint8_t* descriptor, std::uint32_t* count, void* fullFrustum, std::uint32_t index) {
    if (!IsSun(light)) return originalCull(light, descriptor, count, fullFrustum, index);
    const int i = CascadeOf(light, descriptor);
    FirstCall(cullSeen, "Sun cascade cull", i);
    if (i < 0) return originalCull(light, descriptor, count, fullFrustum, index);
    bool skip = false, record = false, trackActors = false, shouldMask = false, vrSkipList = false;
    std::size_t reserveHint = 0;
    {
        std::scoped_lock guard(lock);
        if (i == 0) PlanLocked(light);
        const bool samePlan = planned && reinterpret_cast<std::uintptr_t>(light) == planLight;
        skip = samePlan && (kept >> i & 1) && !(drainMask >> i & 1);
        if (skip) {
            pending |= 1u << i;
            culled &= ~(1u << i);
            ++counters.cullsSkipped;
            MarkReceivers(static_cast<std::uint32_t>(i), descriptor);
        } else {
            pending &= ~(1u << i);
            if (samePlan) culled |= 1u << i;
            const auto& s = GetSettings();
            const bool live = liveEnabled.load(std::memory_order_relaxed);
            const bool cadenceOn = live && cascadesLive.load(std::memory_order_relaxed) && (!viewInterior || s.labInteriorCadence) && samePlan;
            record = markHooks && cadenceOn && marksLive.load(std::memory_order_relaxed) && view.count >= 2 &&
                     static_cast<std::uint32_t>(i) >= (view.count >= 3 ? view.count - 2 : 1u);
            if (record) reserveHint = receivers[i].size() + 64;
            const bool canNearWait = s.cadence.nearInterval >= 2 || s.cadence.nearMaxAgeMs > 0.0f || s.crunchyBiscuit007 || s.labToggleNearAge;
            trackActors = markHooks && s.redrawMovingActors && cadenceOn && !(kept >> i & 1) && (i > 0 || canNearWait);
            shouldMask = (i > 0 || s.labMaskNearest) && s.receiverMask && live && maskLive.load(std::memory_order_relaxed) &&
                         (masksReady >> i & 1) && (masksSafe || s.receiverMask == 1);
            vrSkipList = vrAccumulateFirst && s.labVrSkip && i > 0 && samePlan;
        }
    }
    if (skip) {
        // Skyrim VR with early accumulation registers each accumulator's object list (+0xC0, count +0xD0) into its batches in
        // chunks (0x13087D0, twice a frame), after the culls: a skipped cull would leave last frame's list there to be
        // registered again into batches that still hold it, which links a pass into itself and hangs the draw (the cycle
        // Community Shaders Expanded's VR batch fix suppresses). Its list is emptied instead.
        if (vrAccumulateFirst && GetSettings().labVrSkip)
            if (auto* accumulator = At<std::uint8_t*>(descriptor, layout->descriptorAccumulator)) At<std::uint32_t>(accumulator, 0xD0) = 0;
        if (count) ++*count;
        return;
    }
    std::vector<RE::NiPointer<RE::NiAVObject>> recorded;
    if (record) {
        recorded.reserve(reserveHint);
        capture = &recorded;
    }
    std::vector<TrackedActor> recordedActors;
    if (trackActors) {
        recordedActors.reserve(16);
        captureActors = &recordedActors;
    }
    const bool timedCull = timing.load(std::memory_order_relaxed);
    const auto begin = timedCull ? Ticks() : 0;
    if (shouldMask) {
        cullMaskTested = cullMaskRejected = cullMaskApplied = 0;
        maskCascade = i;
    }
    originalCull(light, descriptor, count, fullFrustum, index);
    maskCascade = -1;
    capture = nullptr;
    captureActors = nullptr;
    const auto cullElapsed = timedCull ? static_cast<std::uint64_t>(Ticks() - begin) : 0;
    if (record || trackActors || shouldMask || timedCull) {
        std::scoped_lock guard(lock);
        if (timedCull) counters.cullTicks[i] += cullElapsed;
        if (shouldMask) {
            counters.maskTested[i] += cullMaskTested;
            counters.maskRejected[i] += cullMaskRejected;
            counters.maskApplied[i] += cullMaskApplied;
            maskWindowTested += cullMaskTested;
            maskWindowLeft += cullMaskApplied;
        }
        if (planned && reinterpret_cast<std::uintptr_t>(light) == planLight) {
            if (record) {
                receivers[i].swap(recorded);  // old NiPointers are released after lock drops
                receiversValid |= 1u << i;
            }
            if (trackActors) cascadeActors[i].swap(recordedActors);
        }
    }
    // Skyrim VR with early accumulation ([Lab] VrSkip): the cull only lists the cascade's objects (accumulator +0xC0, 16-byte
    // entries, count +0xD0) and 0x13087D0 registers and marks them later; that list is the cascade's receivers, kept for
    // the frames whose cull is skipped.
    if (vrSkipList)
        if (auto* accumulator = At<std::uint8_t*>(descriptor, layout->descriptorAccumulator)) {
            const auto listed = At<std::uint32_t>(accumulator, 0xD0);
            auto* entries = At<std::uint8_t*>(accumulator, 0xC0);
            std::vector<RE::NiPointer<RE::NiAVObject>> listedObjects;
            listedObjects.reserve(listed);
            for (std::uint32_t k = 0; entries && k < listed; ++k)
                if (auto* object = At<RE::NiAVObject*>(entries, k * 0x10)) listedObjects.emplace_back(object);
            {
                std::scoped_lock guard(lock);
                if (planned && reinterpret_cast<std::uintptr_t>(light) == planLight) {
                    receivers[i].swap(listedObjects);
                    receiversValid |= 1u << i;
                }
            }
        }
}

void RenderBody(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags) {
    const bool sun = IsSun(light);
    if (!sun) {
        // Another light drawing into the sun's maps would overwrite a kept cascade.
        if (descriptor && light) {
            const auto target = At<std::int32_t>(descriptor, layout->descriptorTarget);
            if (target == targetSunMaps || target == targetVolumetricMaps) {
                std::scoped_lock guard(lock);
                cadence.Forget(~0u);
                ++counters.foreign;
            }
        }
        lamps::FitMapArea(descriptor);
        if (lamps::Render(light, descriptor, count, flags, originalRender)) return;
        return originalRender(light, descriptor, count, flags);
    }
    const int i = CascadeOf(light, descriptor);
    FirstCall(renderSeen, "Shadow map render", i);
    if (i < 0) {  // the sun's focus shadows draw into the lamps' slices
        lamps::FitSunFocusMap(descriptor);
        originalRender(light, descriptor, count, flags);
        lamps::Written(descriptor);
        return;
    }
    bool skip = false, drain = false;
    {
        std::scoped_lock guard(lock);
        if (reinterpret_cast<std::uintptr_t>(light) != planLight) {
            cadence.Forget(~0u);  // another sun light draws the sun's maps
            pending = 0;
            ++counters.foreign;
        }
        if (planThread && GetCurrentThreadId() != planThread && !threadsDiffer) {
            threadsDiffer = true;
            kept = 0;
            logger::warn("Staggered cascades off for this session: the sun's cascades drew on another thread than they culled on");
        }
        skip = (pending >> i & 1) && reinterpret_cast<std::uintptr_t>(light) == planLight;
        if (skip) ++counters.rendersSkipped;
        drain = !skip && (drainMask >> i & 1) && (kept >> i & 1) && reinterpret_cast<std::uintptr_t>(light) == planLight && snapshots[i].valid;
        if (drain && layout == &vr && !RestoreVrCameras(light, static_cast<std::uint32_t>(i))) {
            drain = false;  // a camera's eye storage changed since it drew: this frame's cull stands, so it draws now
            kept &= ~(1u << i);
            cadence.Forget(1u << i);
        }
        if (drain) {
            ++counters.rendersSkipped;
            culled &= ~(1u << i);
        }
    }
    if (drain) {
        auto& clear = At<std::uint8_t>(descriptor, layout->descriptorClear);
        const auto wasClear = clear;
        clear = 0;
        if (layout == &vr && GetSettings().labVrCopyGuard) drainSlice = At<std::uint32_t>(descriptor, layout->descriptorSlice);
        draining = true;
        const bool timedDrain = timing.load(std::memory_order_relaxed);
        const auto drainBegin = timedDrain ? Ticks() : 0;
        originalRender(light, descriptor, count, flags);
        const auto drainElapsed = timedDrain ? static_cast<std::uint64_t>(Ticks() - drainBegin) : 0;
        draining = false;
        drainSlice = ~0u;
        clear = wasClear;
        std::scoped_lock guard(lock);
        if (timedDrain) counters.drainTicks[i] += drainElapsed;
        RestoreDescriptor(light, static_cast<std::uint32_t>(i));
        return;
    }
    if (skip) {
        ReleaseSceneAccum(light);
        if (count) ++*count;
        return;
    }
    const bool timed = timing.load(std::memory_order_relaxed);
    const auto begin = timed ? Ticks() : 0;
    if (!(flags & volumetricPass)) lamps::SetSunCascadeDraw(i);
    if (!lamps::RenderSun(light, descriptor, i, count, flags, originalRender)) originalRender(light, descriptor, count, flags);
    if (!(flags & volumetricPass)) lamps::SetSunCascadeDraw(-1);
    const auto elapsed = timed ? static_cast<std::uint64_t>(Ticks() - begin) : 0;
    if (flags & volumetricPass) {
        volumetricFrame.store(presentCount.load(std::memory_order_relaxed), std::memory_order_relaxed);
        if (timed) {
            std::scoped_lock guard(lock);
            counters.volumetricTicks[i] += elapsed;
        }
        return;
    }
    std::scoped_lock guard(lock);
    if (timed) counters.drawTicks[i] += elapsed;
    const auto bit = 1u << i;
    // Only a draw of this plan's cull stands for the plan's view; a draw without one drew an empty accumulator.
    const bool current = (culled & bit) && reinterpret_cast<std::uintptr_t>(light) == planLight &&
                         At<std::int32_t>(descriptor, layout->descriptorTarget) == targetSunMaps &&
                         At<std::uint32_t>(descriptor, layout->descriptorSlice) == static_cast<std::uint32_t>(i);
    culled &= ~bit;
    if (!current) {
        cadence.Forget(bit);
        snapshots[i].valid = false;
        cascadeActors[i].clear();
        return;
    }
    Save(light, static_cast<std::uint32_t>(i));
    cadence.Rendered(bit, view);
}
// Every shadow map's render, timed on the GPU for [Lab] GpuTimer.
void RenderThunk(void* light, std::uint8_t* descriptor, std::uint32_t* count, std::uint32_t flags) {
    if (GetSettings().labGpuTimer && !frames::Installed()) frames::Install();  // the swap chain did not exist yet at load
    gpu::MapBegin(!IsSun(light));
    RenderBody(light, descriptor, count, flags);
    gpu::MapEnd();
}

constexpr std::uint8_t cullPrologue[]{0x48, 0x8B, 0xC4, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x68, 0xA9, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00};
constexpr std::uint8_t renderPrologue[]{0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D,
                                        0xA8, 0xF8, 0xFE, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xE0, 0x01, 0x00, 0x00};
// RenderMap's release of sceneAccumArray (mov rbx, [rcx+0x528]) and its count increment (inc dword ptr [r13]), which a
// skipped render does itself.
constexpr std::uint8_t renderReleaseArray[]{0x48, 0x8B, 0x99, 0x28, 0x05, 0x00, 0x00};
constexpr std::uint8_t renderIncrement[]{0x41, 0xFF, 0x45, 0x00};
// VR 1.4.15: the cull, and the render's release (mov rdi, [r14+0x588], +0x7F) and increment (+0xC9).
constexpr std::uint8_t vrCullPrologue[]{0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                                        0x48, 0x8D, 0x68, 0xA9, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00};
constexpr std::uint8_t vrRenderReleaseArray[]{0x49, 0x8B, 0xBE, 0x88, 0x05, 0x00, 0x00};
// The cull's count increment near its end is checked by tools/verify_port.py.

template <std::size_t Site>
void DrainSite(void* a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e, std::uint64_t f) {
    if (draining) return;
    if (lampPassActive.load(std::memory_order_relaxed)) {
        if (lamps::FilterPass(static_cast<RE::BSRenderPass*>(a), static_cast<std::uint32_t>(b), (c & 0xFF) != 0)) return;
        if (lampPassBackstop.load(std::memory_order_relaxed)) {
            const bool prev = lamps::SetViaSite(true);
            originalPassSite[Site](a, b, c, d, e, f);
            lamps::SetViaSite(prev);
            return;
        }
    }
    originalPassSite[Site](a, b, c, d, e, f);
}
// VR 1.4.15: the SetupAndDrawPass calls in the batch renderer's two pass loops, at the same offsets as SE (Ghidra Combined:
// VR 0x134950E and 0x134A8D5, the only calls of SetupAndDrawPass 0x1349680 in 0x1349270 and 0x134A6F0).
constexpr std::array<std::uint32_t, 2> vrPassSites{0x29E, 0x1E5};

// Skyrim VR 1.4.15: the shadow map render is hooked at its six calls rather than at its entry, where Community Shaders
// Expanded puts its own guard (a crash fix that checks the same prologue): call hooks chain with it in either order.
// Ghidra Combined, SkyrimVR_1_4_15.exe: BSShadowDirectionalLight::Render 0x141356F8D, 0x141356FE6, 0x14135704B;
// BSShadowFrustumLight::Render 0x14136FED6, 0x14136FF43; the parabolic light's render 0x1413713F3.
constexpr std::array<std::uintptr_t, 6> vrRenderCalls{0x1356F8D, 0x1356FE6, 0x135704B, 0x136FED6, 0x136FF43, 0x13713F3};
std::uintptr_t HookRenderCallsVR(std::uintptr_t render) {
    const auto base = REL::Module::get().base();
    for (const auto rva : vrRenderCalls) {
        const auto site = base + rva;
        std::int32_t relative = 0;
        std::memcpy(&relative, reinterpret_cast<const void*>(site + 1), sizeof(relative));
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8 || site + 5 + relative != render) {
            logger::warn("Shadow map render: the call at {} is not the game's call of {}; not hooked", reinterpret_cast<const void*>(site),
                         reinterpret_cast<const void*>(render));
            return 0;
        }
    }
    auto& trampoline = SKSE::GetTrampoline();
    for (const auto rva : vrRenderCalls) trampoline.write_call<5>(base + rva, reinterpret_cast<std::uintptr_t>(&RenderThunk));
    logger::info("Shadow map render: hooked its six calls (Skyrim VR)");
    return render;
}

bool InstallDrain() {
    if (!vrPassSites[0] || !vrPassSites[1]) {
        logger::info("Skyrim VR drain for kept cascades: not available in this build");
        return false;
    }
    const auto pass = REL::RelocationID(100854, 107644).address();
    const std::array<std::uintptr_t, 2> sites{REL::RelocationID(100852, 107642).address() + vrPassSites[0],
                                              REL::RelocationID(100877, 107667).address() + vrPassSites[1]};
    for (const auto site : sites) {
        std::int32_t relative = 0;
        std::memcpy(&relative, reinterpret_cast<const void*>(site + 1), sizeof(relative));
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
            logger::warn("Skyrim VR drain for kept cascades off: no call at the pass draw {}", reinterpret_cast<const void*>(site));
            return false;
        }
        if (site + 5 + relative != pass)  // another mod's hook there (CSX hooks these calls too): ours goes in front of it
            logger::info("Skyrim VR drain: the pass draw at {} already calls {} (another mod's hook); chained", reinterpret_cast<const void*>(site),
                         patch::ModuleOf(site + 5 + relative));
    }
    // A drained cascade's eye-buffer copy would overwrite its kept map: no drain without that copy hooked.
    if (GetSettings().labVrCopyGuard && !HookCopyRegion()) return false;
    auto& trampoline = SKSE::GetTrampoline();
    originalPassSite[0] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[0], reinterpret_cast<std::uintptr_t>(&DrainSite<0>)));
    originalPassSite[1] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[1], reinterpret_cast<std::uintptr_t>(&DrainSite<1>)));
    logger::info("Skyrim VR drain for kept cascades: hooked the batch renderer's two pass-draw calls");
    return true;
}

// SE/AE (the nearest and inner cascades' waits): the same two calls the lamps filter (LampShadows.cpp), SE +0x29E/+0x1E5, AE +0x28F/+0xED.
// Other plugins (SPS, SSE Engine Fixes) may have hooked them first; their hooks then run beneath ours.
bool InstallFlatDrain() {
    const bool ae = REL::Module::IsAE();
    const std::array<std::uintptr_t, 2> sites{REL::RelocationID(100852, 107642).address() + (ae ? 0x28F : 0x29E),
                                              REL::RelocationID(100877, 107667).address() + (ae ? 0xED : 0x1E5)};
    for (const auto site : sites) {
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8) {
            logger::warn("The nearest and inner cascades draw every frame: the pass draw at {} is not a call", reinterpret_cast<const void*>(site));
            return false;
        }
    }
    auto& trampoline = SKSE::GetTrampoline();
    originalPassSite[0] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[0], reinterpret_cast<std::uintptr_t>(&DrainSite<0>)));
    originalPassSite[1] = reinterpret_cast<PassFn>(trampoline.write_call<5>(sites[1], reinterpret_cast<std::uintptr_t>(&DrainSite<1>)));
    logger::info("Draw-only waits for the nearest and inner cascades: hooked the batch renderer's two pass-draw calls; those cascades still gather their casters every frame");
    return true;
}

template <std::size_t Site>
std::uint64_t RegisterThunk(void* accumulator, RE::NiAVObject* object, std::uint64_t mode) {
    if (maskCascade >= 0 && object) {
        const auto& bound = object->worldBound;
        const double center[3]{bound.center.x, bound.center.y, bound.center.z};
        ++cullMaskTested;
        if (masks[maskCascade].Rejects(center, bound.radius)) {
            ++cullMaskRejected;
            if (double nearest = 0.0; probeBudget[maskCascade] > 0 &&
                                      masks[maskCascade].Covers(center, bound.radius, probeCell[maskCascade][0], probeCell[maskCascade][1], nearest)) {
                --probeBudget[maskCascade];
                const auto* parent = object->parent;
                logger::info("Mask probe: cascade {} leaves out '{}' (parent '{}') at ({:.0f}, {:.0f}, {:.0f}) radius {:.0f}, nearest light depth {:.0f}, "
                             "probe cell deepest {:.0f}{}",
                             maskCascade, object->name.c_str(), parent ? parent->name.c_str() : "", center[0], center[1], center[2], bound.radius,
                             nearest, masks[maskCascade].Deepest(probeCell[maskCascade][0], probeCell[maskCascade][1]),
                             masksSafe ? "" : " (counted only: camera moving)");
            }
            if (masksSafe && GetSettings().receiverMask == 2 && maskLive.load(std::memory_order_relaxed)) {
                // Left out of the cascade's map, but still marked as a receiver of it, as RegisterObject does after building
                // the passes this skips.
                ++cullMaskApplied;
                auto* acc = static_cast<std::uint8_t*>(accumulator);
                const auto shadowMaps = At<std::uint32_t>(acc, 0x160);
                auto* property = At<std::uint8_t*>(object, 0x128);
                auto* lightData = property ? At<std::uint8_t*>(property, 0x70) : nullptr;
                if (shadowMaps && lightData) {
                    if (shadowMaps == 0xFFFF) At<std::uint32_t>(lightData, 0x1C) = 0;
                    else At<std::uint32_t>(lightData, 0x1C) |= At<std::uint32_t>(acc, 0x164);
                }
                if (capture) capture->emplace_back(object);
                return 1;
            }
        }
    }
    const auto result = originalRegister[Site](accumulator, object, mode);
    if (capture && object) capture->emplace_back(object);
    if (captureActors && object) TrackActor(object);
    return result;
}
// The cull's registration loop (74809 / 76558) calls RegisterObject (99923 / 106567) at SE +0x73/+0x159, AE 1.6.1170 and
// 1.7.104 +0xD3/+0x199 (Ghidra Combined). Other plugins' hooks there run beneath ours. Bottled Shaders' HiZ occlusion hooks the
// first site after kPostLoad and only while it still calls RegisterObject: beside it ours go in after data load (InstallLate)
// and chain onto its hook.
bool marksDeferred = false;
bool drainDeferred = false;  // beside Open Shaders on AE the pass-draw hooks go in after data load (InstallLate)
bool InstallMarks(bool chain = false) {
    const bool ae = REL::Module::IsAE();
    const auto loop = REL::RelocationID(74809, 76558).address();
    const auto registerObject = REL::RelocationID(99923, 106567).address();
    const std::array<std::uintptr_t, 2> sites{loop + (ae ? 0xD3 : 0x73), loop + (ae ? 0x199 : 0x159)};
    for (const auto site : sites) {
        std::int32_t relative = 0;
        std::memcpy(&relative, reinterpret_cast<const void*>(site + 1), sizeof(relative));
        if (*reinterpret_cast<const std::uint8_t*>(site) != 0xE8 || (!chain && site + 5 + relative != registerObject)) {
            logger::warn("Waiting middle and far cascades keep gathering their casters: the registration call at {} is not the game's",
                         reinterpret_cast<const void*>(site));
            return false;
        }
    }
    auto& trampoline = SKSE::GetTrampoline();
    originalRegister[0] = reinterpret_cast<RegisterFn>(trampoline.write_call<5>(sites[0], reinterpret_cast<std::uintptr_t>(&RegisterThunk<0>)));
    originalRegister[1] = reinterpret_cast<RegisterFn>(trampoline.write_call<5>(sites[1], reinterpret_cast<std::uintptr_t>(&RegisterThunk<1>)));
    logger::info("Receiver marks: hooked the cull's two object registrations; waiting middle and far cascades skip their gather");
    return true;
}

bool Matches(std::uintptr_t address, std::span<const std::uint8_t> bytes, const char* what) {
    if (std::memcmp(reinterpret_cast<const void*>(address), bytes.data(), bytes.size()) == 0) return true;
    logger::warn("Staggered cascades off: {} at {} is not the expected game code", what, reinterpret_cast<const void*>(address));
    return false;
}
}  // namespace

std::string GpuWindow() { return GpuWindowText(); }

void CaptureReceiverDepth() {
    if (!GetSettings().receiverMask || REL::Module::IsVR()) return;
    const auto frame = presentCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (const auto* eyeCamera = RE::Main::WorldRootCamera()) {
        std::scoped_lock guard(poseLock);
        poses[frame % poses.size()] = {frame, eyeCamera->world.translate, ViewAxis(const_cast<RE::NiCamera*>(eyeCamera))};
    }
    if (!liveEnabled.load(std::memory_order_relaxed) || !maskLive.load(std::memory_order_relaxed)) {
        ++captureCounts[0];
        return;
    }
    static const bool configured = [] {
        receivers::SetTiming(GetSettings().diagnostics);
        receivers::SetDirectCells(GetSettings().labCellsDirect);
        return true;
    }();
    (void)configured;
    // Compile the capture compute shaders as soon as the renderer context exists (at the main menu), before any early out.
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    if (renderer) receivers::Warm(renderer->GetRuntimeData().context);
    // Nothing is captured where the masks cannot use it: no sun plan in the last frames (interiors), the masks paused for a
    // while yet, or the camera moving (more than 3 units or 0.2 degrees since the last frame; the masks wait for it to
    // stand still).
    const auto vf = viewsFrame.load(std::memory_order_relaxed);
    if (!vf || vf + 2 < frame) {
        ++captureCounts[1];
        return;
    }
    if (capturePaused.load(std::memory_order_relaxed)) {
        ++captureCounts[2];
        return;
    }
    if (GetSettings().receiverMask == 2) {
        std::scoped_lock guard(poseLock);
        const auto& was = poses[(frame - 1) % poses.size()];
        const auto& now = poses[frame % poses.size()];
        if (was.frame + 1 == frame && now.frame == frame) {
            const double dx = now.eye.x - was.eye.x, dy = now.eye.y - was.eye.y, dz = now.eye.z - was.eye.z;
            const double turned = static_cast<double>(now.axis.x * was.axis.x + now.axis.y * was.axis.y + now.axis.z * was.axis.z);
            if (dx * dx + dy * dy + dz * dz > 9.0 || turned < 0.999994) {
                ++captureCounts[3];
                return;
            }
        }
    }
    auto* state = RE::BSGraphics::State::GetSingleton();
    auto* camera = RE::Main::WorldRootCamera();
    if (!renderer || !state || !camera) {
        ++captureCounts[4];
        return;
    }
    const auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
    if (!depth.texture || !depth.depthSRV) {
        ++captureCounts[5];
        return;
    }
    // The camera cache's entries (SE/AE: 0x290 bytes; camera +0x00, view data +0x10 with the unjittered view-projection at
    // +0x130, the camera-relative origin +0x260), read raw: CommonLib's multi-runtime build sizes them for VR.
    const auto& cache = state->GetRuntimeData().cameraDataCacheA;
    const auto* base = reinterpret_cast<const std::uint8_t*>(cache.data());
    const std::uint8_t* entry = nullptr;
    for (std::uint32_t k = 0; base && k < cache.size(); ++k) {
        const auto* e = base + static_cast<std::size_t>(k) * 0x290;
        if (*reinterpret_cast<RE::NiCamera* const*>(e) == camera) {
            entry = e;
            break;
        }
    }
    if (!entry) {
        if (++captureCounts[6] == 1 && base) {
            // Diagnostics, once: where the camera's pointer lies in the cache instead (another entry size).
            std::string seen;
            const auto* words = reinterpret_cast<RE::NiCamera* const*>(base);
            for (std::size_t w = 0; w < static_cast<std::size_t>(cache.size()) * 0x290 / 8 && seen.size() < 200; ++w)
                if (words[w] == camera) seen += std::format(" +0x{:X}", w * 8);
            logger::info("Receiver capture: the camera is not at a 0x290 step of the camera cache ({} entries); found at{}", cache.size(),
                         seen.empty() ? " none" : seen);
        }
        return;
    }
    // Dynamic resolution (the game's, or an upscaler driving it) draws the frame into the top left of the full-size targets:
    // only that part of the depth is read, as the whole view, at the scale the plan saw while the scene drew (an upscaler sets
    // it back to 1 before Present). A frame whose scale just changed is skipped.
    presentScale.store(state->GetRuntimeData().dynamicResolutionWidthRatio, std::memory_order_relaxed);
    float scaleX = 1.0f, scaleY = 1.0f;
    {
        std::scoped_lock guard(viewsLock);
        if (!currentViews.scaleSteady) {
            ++captureCounts[8];
            return;
        }
        scaleX = currentViews.scaleX;
        scaleY = currentViews.scaleY;
    }
    ++captureCounts[7];
    D3D11_TEXTURE2D_DESC desc{};
    depth.texture->GetDesc(&desc);
    const auto drawnWidth = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(desc.Width * static_cast<double>(scaleX)))),
               drawnHeight = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(desc.Height * static_cast<double>(scaleY))));
    float viewProj[16];
    std::memcpy(viewProj, entry + 0x10 + 0x130, sizeof(viewProj));
    const auto* adjust = reinterpret_cast<const float*>(entry + 0x260);
    const double origin[3]{adjust[0], adjust[1], adjust[2]};
    // This frame's cascade light spaces, as the cell pass's rows, kept with the frame number for the masks built from it.
    receivers::CellViews cells{};
    {
        std::scoped_lock guard(viewsLock);
        auto& stored = viewsAt[frame % viewsAt.size()];
        stored = currentViews;
        stored.frame = frame;
        for (std::uint32_t c = 0; c < stored.count; ++c) {
            if (!receivers::Mask::CellViewOf(stored.views[c], {origin[0], origin[1], origin[2]}, cells.views[c])) break;
            if (GetSettings().labGpuAir) {
                cells.views[c].airFrom = static_cast<float>(stored.air[c][0]);
                cells.views[c].airTo = static_cast<float>(std::min(stored.air[c][1], 1e7));
            }
            ++cells.count;
        }
        stored.count = cells.count;
    }
    // At Present the main depth is still bound for writing, and a bound depth reads as nothing in a compute shader: the
    // render targets are set again without it for the capture and restored after.
    auto* context = renderer->GetRuntimeData().context;
    REX::W32::ID3D11RenderTargetView* targets[8]{};
    REX::W32::ID3D11DepthStencilView* bound = nullptr;
    context->OMGetRenderTargets(8, targets, &bound);
    std::uint32_t used = 0;
    for (std::uint32_t k = 0; k < 8; ++k)
        if (targets[k]) used = k + 1;
    if (bound) context->OMSetRenderTargets(used, targets, nullptr);
    const bool reversed = ReversedDepth(viewProj);
    static std::atomic_bool loggedDirection[2]{};
    if (!loggedDirection[reversed].exchange(true, std::memory_order_relaxed))
        logger::info("Receiver capture: the depth is {}", reversed ? "reversed (near 1, far 0)" : "standard (near 0, far 1)");
    receivers::Capture(context, reinterpret_cast<REX::W32::ID3D11ShaderResourceView*>(depth.depthSRV), drawnWidth, drawnHeight, viewProj, frame, origin, reversed, cells.count ? &cells : nullptr);
    if (bound) context->OMSetRenderTargets(used, targets, bound);
    for (auto* target : targets)
        if (target) target->Release();
    if (bound) bound->Release();
}

bool Install() {
    const bool isVR = REL::Module::IsVR();
    if (isVR && !GetSettings().vrCascades) {
        logger::info("Staggered cascades off on Skyrim VR ([VR] StaggeredCascades=0)");
        return false;
    }
    layout = isVR ? &vr : &flat;
    sunVtable = RE::VTABLE_BSShadowDirectionalLight[0].address();
    const auto cull = REL::RelocationID(100818, 107602).address();
    const auto render = REL::RelocationID(100820, 107604).address();
    // AE moved RenderMap's increment two bytes on (SE +0xAD, AE 1.6.x and 1.7.104 +0xAF); VR's is at +0xC9.
    const auto increment = render + (isVR ? 0xC9 : REL::Module::IsAE() ? 0xAF : 0xAD);
    const std::span<const std::uint8_t> release = isVR ? std::span<const std::uint8_t>(vrRenderReleaseArray) : std::span<const std::uint8_t>(renderReleaseArray);
    if (!Matches(render + (isVR ? 0x7F : 0x61), release, "the shadow map render's scene array release") ||
        !Matches(increment, renderIncrement, "the shadow map render's count increment"))
        return false;
    // The cull has two callers (Ghidra Combined, SE, AE 1.6.1170, AE 1.7.104): the sun's Accumulate, once per cascade, and
    // the spot lamps' Accumulate. The sun's call is hooked rather than the cull's entry, which SSE Engine Fixes detours (its
    // BSLightingShaderProperty shadowmap fix); its hook then runs beneath ours, untouched. Where the call is not the
    // expected one, the entry is detoured instead, if it is still the game's code.
    const bool ae = REL::Module::IsAE();
    const auto accumulate = isVR ? *reinterpret_cast<const std::uintptr_t*>(sunVtable + 9 * sizeof(std::uintptr_t))
                                 : REL::RelocationID(101494, 108488).address();
    std::uintptr_t cullStub = patch::HookCall("Sun cascade cull", accumulate + (isVR ? 0x140 : ae ? 0xA8 : 0xB2), cull,
                                              reinterpret_cast<const void*>(&CullThunk));
    if (!cullStub) {
        cullStub = isVR ? patch::HookEntry("Sun cascade cull", cull, vrCullPrologue, 6, reinterpret_cast<const void*>(&CullThunk))
                        : patch::HookEntry("Sun cascade cull", cull, cullPrologue, 5, reinterpret_cast<const void*>(&CullThunk));
    }
    if (!cullStub) return false;
    originalCull = reinterpret_cast<CullFn>(cullStub);
    const auto renderStub = isVR ? HookRenderCallsVR(render)
                                 : patch::HookEntry("Shadow map render", render, std::span<const std::uint8_t>(renderPrologue), 6,
                                                    reinterpret_cast<const void*>(&RenderThunk));
    if (!renderStub) {
        // The cull hook only ever skips a cull after a plan, and plans keep nothing without the render hook's snapshots.
        logger::warn("Staggered cascades off: the cull hook stays in place and passes every cull on");
        return false;
    }
    originalRender = reinterpret_cast<RenderFn>(renderStub);
    if (isVR) {
        vrDrain = InstallDrain();
    } else if (compat::OpenShadersAE()) {
        drainDeferred = true;
        logger::info("The pass-draw hooks wait for Open Shaders' own (its persistent-pass hook needs them untouched; after data load)");
    } else {
        flatDrain = InstallFlatDrain();
    }
    if (!isVR && flatDrain && !GetSettings().labNoMarks) {
        if (compat::BottledShaders()) {
            marksDeferred = true;
            logger::info("Receiver marks wait for Bottled Shaders' HiZ occlusion to hook the registration first (after data load)");
        } else {
            markHooks = InstallMarks();
        }
    }
    timing.store(GetSettings().diagnostics);
    cascadesLive.store(GetSettings().cascadeCadence);
    gpu::Enable(GetSettings().labGpuTimer);
    if (GetSettings().labGpuTimer && !frames::Install()) logger::info("GPU timer: no frame clock (the renderer has no swap chain yet)");
    if (const auto* setting = RE::INISettingCollection::GetSingleton() ? RE::INISettingCollection::GetSingleton()->GetSetting("iNumSplits:Display") : nullptr)
        logger::info("Staggered cascades installed (iNumSplits {})", setting->GetInteger());
    else
        logger::info("Staggered cascades installed");
    return true;
}

void InstallLate() {
    if (drainDeferred) {
        drainDeferred = false;
        flatDrain = InstallFlatDrain();
        if (flatDrain && !GetSettings().labNoMarks && !markHooks) markHooks = InstallMarks(true);
    }
    if (!marksDeferred) return;
    marksDeferred = false;
    if (!markHooks) markHooks = InstallMarks(true);
}

namespace {
RE::Setting* FindGameSetting(const char* name) {
    RE::Setting* setting = nullptr;
    if (auto* ini = RE::INISettingCollection::GetSingleton()) setting = ini->GetSetting(name);
    if (!setting)
        if (auto* prefs = RE::INIPrefSettingCollection::GetSingleton()) setting = prefs->GetSetting(name);
    return setting;
}
RE::Setting* FindAccumulateFirst() { return FindGameSetting("bAccumulateShadowMapsFirst:VR"); }
std::atomic<RE::Setting*> accumulateFirst{nullptr};
std::atomic<int> accumulateFirstPending{-1};
}  // namespace

void CheckGameSettings() {
    if (!REL::Module::IsVR() || !originalRender) return;  // not installed
    const RE::Setting* setting = nullptr;
    if (auto* ini = RE::INISettingCollection::GetSingleton()) setting = ini->GetSetting("bAccumulateShadowMapsFirst:VR");
    if (!setting)
        if (auto* prefs = RE::INIPrefSettingCollection::GetSingleton()) setting = prefs->GetSetting("bAccumulateShadowMapsFirst:VR");
    // Lab (Skyrim VR 1.4.15, null driver): with the game's early accumulation on, the first kept cascade left the shadow
    // map draw looping over its passes for good; with it off, or with the hooks keeping nothing, the game ran normally.
    // Its accumulation jobs then finish later in the frame (FUN 0x1322130); the exact interplay is not yet known.
    std::scoped_lock guard(lock);
    const int requested = accumulateFirstPending.load();  // [VR] AccumulateFirstOff, applied at the next Present
    vrAccumulateFirst = requested >= 0 ? requested != 0 : !setting || setting->GetBool();
    if (vrAccumulateFirst && GetSettings().labVrSkip)
        logger::info("Skyrim VR: bAccumulateShadowMapsFirst:VR is on; kept middle and far cascades skip their cull (their object lists "
                     "emptied, their receivers marked from the last list); the nearest still draws through the drain");
    else if (vrAccumulateFirst)
        // With early accumulation Skyrim VR staggers its cascades itself: RenderMap draws the static casters into a back buffer
        // over iShadowUpdateFrameDelay:VR frames, swaps it in, copies it into the map each frame and only then updates the
        // matrix (0x14134C370). Keeping a cascade drops frames from that schedule (missing and jumping shadows, live headset).
        logger::info("Staggered cascades keep nothing on Skyrim VR while bAccumulateShadowMapsFirst:VR is on (the game's default): "
                     "the game then spreads its cascades over iShadowUpdateFrameDelay:VR frames itself");
    else
        logger::warn("Skyrim VR: bAccumulateShadowMapsFirst:VR is off (SkyrimVR.ini [VR]); with it off the game's sun shadows of things "
                     "outside the view flicker. Set it to 1 (the game's default) for steady shadows; staggered cascades active");
}

// The game reads bAccumulateShadowMapsFirst:VR in every frame's shadow steps and starts its shadow job lists in one step
// and finishes them in another by it (Ghidra, SkyrimVR_1_4_15: 0x141321D80, 0x141322130, 0x1413226E0, RenderDepth
// 0x141323250, the sun's accumulate 0x141356CB0), so a flip waits for Present, between frames.
bool RequestAccumulateFirst(bool& on) {
    if (!REL::Module::IsVR()) return false;
    auto* setting = accumulateFirst.load();
    if (!setting) accumulateFirst.store(setting = FindAccumulateFirst());
    if (!setting) return false;
    const int requested = accumulateFirstPending.load();
    on = !(requested >= 0 ? requested != 0 : setting->GetBool());
    accumulateFirstPending.store(on ? 1 : 0);
    return true;
}
// [VR] AccumulateFirstOff, off and not shipped: with bAccumulateShadowMapsFirst:VR off Skyrim VR loses the sun shadows of things
// outside the view, which flicker as the head turns (lab block 147, Whiterun at 17:00, 2026-12-02: the street under the gate's
// shadow switched between lit and shadowed many times a second, also with Faster Shadows' sun hooks not installed). Its 2.8%
// (5.0% with the staggered cascades) came from not drawing those casters. Kept for the lab switch only.
void SwitchOffAccumulateFirst() {
    if (!REL::Module::IsVR()) return;
    auto* setting = accumulateFirst.load();
    if (!setting) accumulateFirst.store(setting = FindAccumulateFirst());
    if (!setting || !setting->GetBool()) return;
    if (!frames::Install()) {
        logger::info("Skyrim VR: bAccumulateShadowMapsFirst:VR left on (no frame clock to switch it between frames)");
        return;
    }
    accumulateFirstPending.store(0);
    logger::info("Skyrim VR: bAccumulateShadowMapsFirst:VR switched off from the next frame ([VR] AccumulateFirstOff=1); the game's sun "
                 "shadows of things outside the view will flicker");
}
void ApplyAccumulateFirst() {
    if (accumulateFirstPending.load(std::memory_order_relaxed) < 0) return;
    const int requested = accumulateFirstPending.exchange(-1);
    auto* setting = accumulateFirst.load();
    if (requested < 0 || !setting) return;
    setting->SetBool(requested != 0);
    std::scoped_lock guard(lock);
    vrAccumulateFirst = requested != 0;
    ResetLocked();
}

bool Draining() noexcept { return draining; }
bool PassSitesHooked() noexcept { return flatDrain || vrDrain; }
void SetLampPassActive(bool active, bool hasEntryBackstop) noexcept {
    lampPassBackstop.store(hasEntryBackstop, std::memory_order_relaxed);
    lampPassActive.store(active, std::memory_order_release);
}

void ToggleMask() {
    const bool now = !maskLive.load();
    maskLive.store(now);
    std::scoped_lock guard(lock);
    maskPause = maskWindowFrames = 0;
    maskWindowTested = maskWindowLeft = 0;
    capturePaused.store(false);
    if (!now) {
        masksReady = 0;
        masksSafe = false;
        lastMaskFrame = 0;
    }
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: receiver masks {} after a window with them {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: receiver masks {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}
void ToggleMarks() {
    const bool now = !marksLive.load();
    marksLive.store(now);
    std::scoped_lock guard(lock);
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: receiver marks {} after a window with them {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: receiver marks {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}
void ToggleInnerAge() {
    const bool now = !innerAgeLive.load();
    innerAgeLive.store(now);
    std::scoped_lock guard(lock);
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: inner cascade age cap {} after a window with it {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: inner cascade age cap {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}

void ToggleRain() {
    const bool now = !rain::Live();
    rain::SetLive(now);
    std::scoped_lock guard(lock);
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: rain occlusion slicing {} after a window with it {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: rain occlusion slicing {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}

void ToggleNearAge() {
    const bool now = !nearAgeLive.load();
    nearAgeLive.store(now);
    std::scoped_lock guard(lock);
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: near cascade age cap {} after a window with it {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: near cascade age cap {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}

void ToggleAggressive() {
    const bool now = !aggressiveLive.load();
    aggressiveLive.store(now);
    std::scoped_lock guard(lock);
    const double seconds = windowStart.time_since_epoch().count()
                               ? std::chrono::duration<double>(std::chrono::steady_clock::now() - windowStart).count()
                               : 0.0;
    if (seconds > 0.0 && windowFrames > 1)
        logger::info("Development toggle: aggressive staggering {} after a window with it {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)",
                     now ? "on" : "off", now ? "off" : "on", windowFrames, seconds, seconds * 1000.0 / windowFrames, windowFrames / seconds);
    else
        logger::info("Development toggle: aggressive staggering {}", now ? "on" : "off");
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
}

void Toggle() {
    // Applied at the next plan (cascade 0's cull), so a switch falls between frames. Without sun shadows (interiors) no
    // plan runs: then it applies here, on the thread that reads the input, before the next frame's lamps and rain.
    std::scoped_lock guard(lock);
    toggleRequested.store(true);
    const auto now = std::chrono::steady_clock::now();
    if (lastPlan.time_since_epoch().count() == 0 || now - lastPlan > 250ms) ApplyToggle(now);
}
void SetLiveEnabled(bool on) {
    std::scoped_lock guard(lock);
    toggleRequested.store(false);
    if (liveEnabled.exchange(on) == on) return;
    receiversValid = 0;
    if (!on) {
        masksReady = 0;
        masksSafe = false;
        lastMaskFrame = 0;
    }
    windowFrames = 0;
    windowStart = std::chrono::steady_clock::now();
    logger::info("Settings page: Faster Shadows {}", on ? "on" : "off");
}
bool LiveEnabled() noexcept { return liveEnabled.load(std::memory_order_relaxed); }
bool Installed() noexcept { return originalRender != nullptr; }
bool CascadesLive() noexcept { return cascadesLive.load(); }
void SetCascadesLive(bool on) noexcept { cascadesLive.store(on); }
bool MaskAvailable() noexcept { return maskAvailable.load(); }
bool MaskLive() noexcept { return maskLive.load(); }
void SetMaskLive(bool on) {
    if (maskLive.exchange(on) == on) return;
    std::scoped_lock guard(lock);
    maskPause = maskWindowFrames = 0;
    maskWindowTested = maskWindowLeft = 0;
    capturePaused.store(false);
    if (!on) {
        masksReady = 0;
        masksSafe = false;
        lastMaskFrame = 0;
    }
}

void Reset(const char* why) {
    std::scoped_lock guard(lock);
    ResetLocked();
    if (GetSettings().diagnostics) logger::info("Cascade history reset: {}", why);
}
}  // namespace fss::sun
