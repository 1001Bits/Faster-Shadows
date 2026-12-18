// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "RainOcclusion.h"

#include "Patch.h"
#include "Settings.h"
#include "SunCascades.h"

#include <Windows.h>

#include <vector>

// Rain occlusion slicing, after Faster Shadows for Fallout 4 ([RainOcclusion] MapFrames). Skyrim (Ghidra Combined, SE
// 1.5.97 first): Main::Precipitation::RenderOcclusion, once a frame while it rains or snows with occlusion on, calls
// Precipitation::SetupMask (25641/26183: UpdateProjection places the occlusion camera along the precipitation direction near
// the main camera, then culls into occlusionData.accumulator) and Precipitation::RenderMask (25642/26184: draws the
// accumulator into the occlusion depth map and writes the emitter's matrix, emitter +0xED0 = T(main camera - occlusion
// camera) * the occlusion camera's camera-relative view-projection, rows 0-2 of T the identity). Here both calls run only
// every MapFrames frames; between, the occlusion camera stays where the map was drawn and only the matrix's translation row
// follows the main camera, so rain stays occluded where the map says. Community Shaders' Skylighting reuses this pass, so
// the slicing stays off while it is loaded.

namespace fss::rain {
namespace {
using SetupFn = void (*)(void* precipitation);
using RenderFn = void (*)(void* precipitation, std::uint8_t* emitter);

struct Sites {
    std::uint32_t setupCall, renderCall;  // RenderOcclusion's calls of SetupMask and RenderMask
    std::uint32_t cameraLoad;             // RenderMask: mov rax, [rip+X] (the world root node), then mov rbx, [rax+0x128]
    std::uint32_t matrixStore;            // RenderMask: movaps [rdi+0xED0], xmm0
    std::uint32_t identityRows;           // RenderMask: movaps xmm0, [rip+X] (T's first row), from which three rows follow
};
constexpr std::uint32_t emitterMatrix = 0xED0, occlusionCamera = 0x50, worldRotate = 0x7C, worldTranslate = 0xA0;
std::uint32_t rootCamera = 0x128;  // the world root node's camera (Skyrim VR: +0x150)
constexpr std::size_t matrixBytes = 0x40, poseBytes = 0x30;

SetupFn originalSetup = nullptr;
RenderFn originalRender = nullptr;
void** worldRootNode = nullptr;
std::uint32_t frames = 3;

struct Last {
    void* precipitation{};
    void* camera{};
    void* main{};
    std::uint8_t* emitter{};
    std::array<float, 3> mainAt{};
    std::array<std::uint8_t, poseBytes> pose{};
    std::array<float, 16> matrix{};
    bool valid{};
} last;
std::uint32_t sinceRender = 0;
bool keptThisFrame = false;
std::uint64_t lastCall = 0;
std::atomic<bool> resetRequested{false};
std::atomic<bool> live{true};  // [Lab] ToggleRain
std::uint64_t renders = 0, keptFrames = 0, nextReport = 0;

void* MainCamera() noexcept {
    auto* root = worldRootNode ? static_cast<std::uint8_t*>(*worldRootNode) : nullptr;
    return root ? *reinterpret_cast<void**>(root + rootCamera) : nullptr;
}
void* OcclusionCamera(void* precipitation) noexcept { return *reinterpret_cast<void**>(static_cast<std::uint8_t*>(precipitation) + occlusionCamera); }
std::array<float, 3> Position(void* object) noexcept {
    std::array<float, 3> at{};
    std::memcpy(at.data(), static_cast<std::uint8_t*>(object) + worldTranslate, sizeof(at));
    return at;
}

// Whether this frame keeps the last map: nothing that places the occlusion camera has changed and its turn has not come.
bool Decide(void* precipitation, std::uint8_t* expectedEmitter = nullptr) {
    const auto tick = GetTickCount64();
    if (tick - lastCall > 250 || resetRequested.exchange(false)) last.valid = false;
    lastCall = tick;
    if (GetSettings().diagnostics && tick >= nextReport) {
        if (nextReport) logger::info("Rain occlusion map: {} draws, {} frames kept", renders, keptFrames);
        renders = keptFrames = 0;
        nextReport = tick + GetSettings().reportSeconds * 1000ull;
    }
    void* camera = precipitation ? OcclusionCamera(precipitation) : nullptr;
    void* main = MainCamera();
    const bool same = last.valid && camera && main && last.precipitation == precipitation && last.camera == camera && last.main == main &&
                      (!expectedEmitter || expectedEmitter == last.emitter) &&
                      std::memcmp(static_cast<std::uint8_t*>(camera) + worldRotate, last.pose.data(), poseBytes) == 0;
    if (!same) {
        if (expectedEmitter && expectedEmitter != last.emitter) last.valid = false;
        return false;
    }
    if (sinceRender + 1 >= frames || !sun::LiveEnabled() || !live.load(std::memory_order_relaxed)) return false;
    ++sinceRender;
    ++keptFrames;
    return true;
}
// A kept frame: the map stays where it was drawn; its matrix follows the main camera (row 3 += d.x row 0 + d.y row 1 + d.z row 2).
void Follow(std::uint8_t* emitter) {
    const auto now = Position(last.main);
    const float d[3]{now[0] - last.mainAt[0], now[1] - last.mainAt[1], now[2] - last.mainAt[2]};
    std::array<float, 16> m = last.matrix;
    for (int c = 0; c < 4; ++c) m[12 + c] += d[0] * m[c] + d[1] * m[4 + c] + d[2] * m[8 + c];
    std::memcpy(emitter + emitterMatrix, m.data(), matrixBytes);
}
// After the engine drew the map and wrote the matrix.
void Record(void* precipitation, std::uint8_t* emitter) {
    sinceRender = 0;
    ++renders;
    void* camera = precipitation ? OcclusionCamera(precipitation) : nullptr;
    void* main = MainCamera();
    if (!camera || !main || !emitter) {
        last.valid = false;
        return;
    }
    last.precipitation = precipitation;
    last.camera = camera;
    last.main = main;
    last.emitter = emitter;
    last.mainAt = Position(main);
    std::memcpy(last.pose.data(), static_cast<std::uint8_t*>(camera) + worldRotate, poseBytes);
    std::memcpy(last.matrix.data(), emitter + emitterMatrix, matrixBytes);
    last.valid = true;
}

// SE: SetupMask and RenderMask are separate calls.
void SetupThunk(void* precipitation) {
    keptThisFrame = Decide(precipitation);
    if (!keptThisFrame) originalSetup(precipitation);
}
void RenderThunk(void* precipitation, std::uint8_t* emitter) {
    if (keptThisFrame) {
        keptThisFrame = false;
        if (emitter && emitter == last.emitter) Follow(emitter);
        else last.valid = false;  // another emitter: the next frame draws
        return;
    }
    originalRender(precipitation, emitter);
    Record(precipitation, emitter);
}
// AE: RenderMask is inlined after the SetupMask call (rbp the precipitation, rbx the emitter). A stub at the call asks
// AeKeep, then either calls SetupMask and resumes, or jumps over the inlined draw to the target of its closing jump; a stub
// at that jump records the drawn matrix.
bool AeKeep(void* precipitation, std::uint8_t* emitter) {
    if (!emitter || !Decide(precipitation, emitter)) return false;
    Follow(emitter);
    return true;
}
void AeRendered(void* precipitation, std::uint8_t* emitter) { Record(precipitation, emitter); }

std::uintptr_t RipTarget(std::uintptr_t at, std::size_t operand, std::size_t length) noexcept {
    std::int32_t relative{};
    std::memcpy(&relative, reinterpret_cast<const void*>(at + operand), sizeof(relative));
    return at + length + static_cast<std::intptr_t>(relative);
}
bool CallsTo(std::uintptr_t site, std::uintptr_t target) noexcept {
    return *reinterpret_cast<const std::uint8_t*>(site) == 0xE8 && RipTarget(site, 1, 5) == target;
}
bool Bytes(std::uintptr_t at, std::initializer_list<std::uint8_t> bytes) noexcept {
    return std::memcmp(reinterpret_cast<const void*>(at), std::data(bytes), bytes.size()) == 0;
}

void Absolute(std::vector<std::uint8_t>& code, std::uintptr_t value) {
    code.insert(code.end(), {0x48, 0xB8});  // mov rax, imm64
    for (int i = 0; i < 8; ++i) code.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
void JumpTo(std::vector<std::uint8_t>& code, std::uintptr_t target) {
    code.insert(code.end(), {0xFF, 0x25, 0, 0, 0, 0});  // jmp [rip+0]
    for (int i = 0; i < 8; ++i) code.push_back(static_cast<std::uint8_t>(target >> (8 * i)));
}
std::uintptr_t Emit(const std::vector<std::uint8_t>& code) {
    auto* at = static_cast<std::uint8_t*>(SKSE::GetTrampoline().allocate(code.size()));
    std::memcpy(at, code.data(), code.size());
    FlushInstructionCache(GetCurrentProcess(), at, code.size());
    return reinterpret_cast<std::uintptr_t>(at);
}

// AE 1.6.1170, 1.6.1179 and 1.7.104 (Ghidra Combined): offsets in Main::Precipitation::RenderOcclusion (26175).
bool InstallAE() {
    const auto occlusion = REL::ID(26175).address();
    const auto setup = REL::ID(26183).address();
    constexpr std::uint32_t precipToRcx = 0xB8, setupCall = 0xBB, resume = 0xC0, cameraLoad = 0xE2, matrixStore = 0x17B, endJump = 0x21C;
    constexpr std::uint32_t rows[3]{0x135, 0x141, 0x14D};
    const auto end = occlusion + endJump;
    const auto epilogue = *reinterpret_cast<const std::uint8_t*>(end) == 0xE9 ? RipTarget(end, 1, 5) : 0;
    const float identity[3][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    bool ok = Bytes(occlusion + precipToRcx, {0x48, 0x8B, 0xCD}) && CallsTo(occlusion + setupCall, setup) &&
              Bytes(occlusion + cameraLoad, {0x48, 0x8B, 0x05}) && Bytes(occlusion + cameraLoad + 7, {0x48, 0x8B, 0xB8, 0x28, 0x01, 0x00, 0x00}) &&
              Bytes(occlusion + matrixStore, {0x0F, 0x11, 0x83, 0xD0, 0x0E, 0x00, 0x00}) && epilogue > end && epilogue < end + 0x200;
    for (int r = 0; ok && r < 3; ++r)
        ok = Bytes(occlusion + rows[r], {0x0F, 0x28, static_cast<std::uint8_t>(0x05 + 8 * r)}) &&
             std::memcmp(reinterpret_cast<const void*>(RipTarget(occlusion + rows[r], 3, 7)), identity[r], sizeof(identity[r])) == 0;
    if (!ok) {
        logger::warn("Rain occlusion slicing off: the rain occlusion code at {} is not the expected game code (or another mod hooks it)",
                     reinterpret_cast<const void*>(occlusion));
        return false;
    }
    worldRootNode = reinterpret_cast<void**>(RipTarget(occlusion + cameraLoad, 3, 7));
    // Stub at the SetupMask call: rcx = rbp, rdx = rbx; AeKeep; kept: on to the closing jump's target; else SetupMask and on.
    std::vector<std::uint8_t> keep{0x48, 0x89, 0xE9, 0x48, 0x89, 0xDA};  // mov rcx, rbp; mov rdx, rbx
    Absolute(keep, reinterpret_cast<std::uintptr_t>(&AeKeep));
    keep.insert(keep.end(), {0xFF, 0xD0, 0x84, 0xC0, 0x75, 29});  // call rax; test al, al; jnz kept (+29: the 29 bytes below)
    keep.insert(keep.end(), {0x48, 0x89, 0xE9});                  // mov rcx, rbp
    Absolute(keep, setup);
    keep.insert(keep.end(), {0xFF, 0xD0});  // call rax
    JumpTo(keep, occlusion + resume);
    JumpTo(keep, epilogue);  // kept
    // Stub at the closing jump: AeRendered(rbp, rbx), then on to its target.
    std::vector<std::uint8_t> drawn{0x48, 0x89, 0xE9, 0x48, 0x89, 0xDA};
    Absolute(drawn, reinterpret_cast<std::uintptr_t>(&AeRendered));
    drawn.insert(drawn.end(), {0xFF, 0xD0});
    JumpTo(drawn, epilogue);
    auto& trampoline = SKSE::GetTrampoline();
    trampoline.write_branch<5>(end, Emit(drawn));
    trampoline.write_branch<5>(occlusion + setupCall, Emit(keep));
    logger::info("Rain occlusion slicing installed: while it rains the occlusion map draws every {} frames, its matrix every frame", frames);
    return true;
}
bool InstallSlicing();
bool installed = false;
}  // namespace

bool Install() { return installed = InstallSlicing(); }
bool Installed() noexcept { return installed; }

namespace {
bool InstallSlicing() {
    const auto& s = GetSettings();
    frames = s.rainMapFrames;
    if (frames <= 1) {
        logger::info("Rain occlusion slicing off (MapFrames {})", frames);
        return false;
    }
    if (GetModuleHandleW(L"CommunityShaders.dll")) {
        logger::info("Rain occlusion slicing off: Community Shaders is loaded (its Skylighting reuses the rain occlusion pass)");
        return false;
    }
    if (REL::Module::IsAE()) return InstallAE();
    // Skyrim VR 1.4.15 (Ghidra Combined): the same two calls at +0xC5/+0xD0 of RenderOcclusion (0x1403BE520), RenderMask
    // (0x1403BF0B0) takes the main camera from the root node's +0x150 (mov rsi) and stores the one matrix per frame from rbx.
    const bool vr = REL::Module::IsVR();
    const Sites sites = vr ? Sites{0xC5, 0xD0, 0x4C, 0x113, 0xAD} : Sites{0xC0, 0xCB, 0x48, 0xE7, 0x9B};
    const auto occlusion = vr ? REL::Module::get().base() + 0x3BE520 : REL::RelocationID(25634, 26175).address();
    const auto setup = vr ? REL::Module::get().base() + 0x3BEEC0 : REL::RelocationID(25641, 26183).address();
    const auto render = vr ? REL::Module::get().base() + 0x3BF0B0 : REL::RelocationID(25642, 26184).address();
    if (vr) rootCamera = 0x150;
    const auto identity = RipTarget(render + sites.identityRows, 3, 7);
    const float rows[12]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const std::uint8_t cameraOp[7]{0x48, 0x8B, static_cast<std::uint8_t>(vr ? 0xB0 : 0x98), static_cast<std::uint8_t>(rootCamera), static_cast<std::uint8_t>(rootCamera >> 8), 0x00, 0x00};
    const bool ok = CallsTo(occlusion + sites.setupCall, setup) && CallsTo(occlusion + sites.renderCall, render) &&
                    Bytes(render + sites.cameraLoad, {0x48, 0x8B, 0x05}) &&
                    std::memcmp(reinterpret_cast<const void*>(render + sites.cameraLoad + 7), cameraOp, sizeof(cameraOp)) == 0 &&
                    Bytes(render + sites.matrixStore, {0x0F, 0x29, static_cast<std::uint8_t>(vr ? 0x83 : 0x87), 0xD0, 0x0E, 0x00, 0x00}) &&
                    Bytes(render + sites.identityRows, {0x0F, 0x28, static_cast<std::uint8_t>(vr ? 0x3D : 0x05)}) &&
                    std::memcmp(reinterpret_cast<const void*>(identity), rows, sizeof(rows)) == 0;
    if (!ok) {
        logger::warn("Rain occlusion slicing off: the rain occlusion code at {} is not the expected game code (or another mod hooks it)",
                     reinterpret_cast<const void*>(occlusion));
        return false;
    }
    worldRootNode = reinterpret_cast<void**>(RipTarget(render + sites.cameraLoad, 3, 7));
    auto& trampoline = SKSE::GetTrampoline();
    originalSetup = reinterpret_cast<SetupFn>(trampoline.write_call<5>(occlusion + sites.setupCall, reinterpret_cast<std::uintptr_t>(&SetupThunk)));
    originalRender = reinterpret_cast<RenderFn>(trampoline.write_call<5>(occlusion + sites.renderCall, reinterpret_cast<std::uintptr_t>(&RenderThunk)));
    logger::info("Rain occlusion slicing installed: while it rains the occlusion map draws every {} frames, its matrix every frame", frames);
    return true;
}
}  // namespace

void Reset() { resetRequested.store(true); }
bool Live() noexcept { return live.load(); }
void SetLive(bool on) noexcept { live.store(on); }
}  // namespace fss::rain
