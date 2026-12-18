// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "ReceiverDepth.h"

#include <Windows.h>
#include <chrono>

namespace fss::receivers {
namespace {
namespace W = REX::W32;

// One group per tile: its threads stride over the tile's pixels and meet in shared words. Depths in [0, 1] order like
// their bit patterns, so integer atomics give the min and max; the sign bit is cleared so a -0 cannot pass for the deepest.
// Channel z records whether any pixel in the tile was sky (so mixed sky+foreground tiles still trace volumetric air to far).
constexpr char shaderSource[] = R"(
Texture2D<float> depthMap : register(t0);
RWTexture2D<float4> tiles : register(u0);
cbuffer Params : register(b0) {
    uint2 size;
    uint tileSize;
    float farDepth;
};
groupshared uint nearest;
groupshared uint deepest;
groupshared uint hasSky;
[numthreads(16, 16, 1)]
void main(uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID, uint lane : SV_GroupIndex) {
    if (lane == 0) {
        nearest = 0x7F800000;
        deepest = 0;
        hasSky = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 begin = groupId.xy * tileSize;
    uint2 end = min(begin + tileSize, size);
    uint lo = 0x7F800000;
    uint hi = 0;
    uint sawSky = 0;
    for (uint y = begin.y + laneId.y; y < end.y; y += 16) {
        for (uint x = begin.x + laneId.x; x < end.x; x += 16) {
            float d = depthMap.Load(int3(x, y, 0));
            if (d == farDepth) {
                sawSky = 1;
                continue;
            }
            uint bits = asuint(saturate(d)) & 0x7FFFFFFF;
            lo = min(lo, bits);
            hi = max(hi, bits);
        }
    }
    InterlockedMin(nearest, lo);
    InterlockedMax(deepest, hi);
    if (sawSky != 0)
        InterlockedOr(hasSky, 1);
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0) {
        float2 range = nearest == 0x7F800000 ? float2(farDepth, farDepth) : float2(asfloat(nearest), asfloat(deepest));
        tiles[groupId.xy] = float4(range, hasSky != 0 ? 1.0 : 0.0, 0.0);
    }
}
)";

// The cell pass: every depth pixel that is not sky, unprojected and placed in each cascade's 32 x 32 receiver cells, keeps
// the deepest light depth per cell (InterlockedMax on the bits of 1 + the depth, which order like the floats; 0: empty).
constexpr char cellSource[] = R"(
Texture2D<float> depthMap : register(t0);
RWByteAddressBuffer cells : register(u0);
cbuffer Params : register(b0) {
    uint2 size;
    uint count;
    float farDepth;
    row_major float4x4 inverse;
    float4 rowX[4];
    float4 rowY[4];
    float4 rowDepth[4];
    float4 span;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= size.x || id.y >= size.y)
        return;
    float d = depthMap.Load(int3(id.xy, 0));
    if (d == farDepth)
        return;
    float2 ndc = float2((id.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (id.y + 0.5) / size.y * 2.0);
    float4 p = mul(float4(ndc, d, 1.0), inverse);
    if (!(p.w > 0.0))
        return;
    p = float4(p.xyz / p.w, 1.0);
    for (uint c = 0; c < count; ++c) {
        float x = dot(rowX[c], p);
        float y = dot(rowY[c], p);
        float depth = dot(rowDepth[c], p);
        if (x < 0.0 || y < 0.0 || x >= 32.0 || y >= 32.0 || depth < 0.0 || depth > span[c])
            continue;
        uint was;
        cells.InterlockedMax((c * 1024 + (uint)y * 32 + (uint)x) * 4, asuint(depth + 1.0), was);
    }
}
)";

// The same with the cells first gathered in group-shared memory: a 16 x 16 pixel group touches few cells, so each is raised
// in the buffer once per group instead of once per pixel (global atomics on few addresses serialize on the GPU).
constexpr char cellSharedSource[] = R"(
Texture2D<float> depthMap : register(t0);
RWByteAddressBuffer cells : register(u0);
cbuffer Params : register(b0) {
    uint2 size;
    uint count;
    float farDepth;
    row_major float4x4 inverse;
    float4 rowX[4];
    float4 rowY[4];
    float4 rowDepth[4];
    float4 span;
};
groupshared uint local[4096];
[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    uint total = min(count, 4u) * 1024;
    for (uint i = lane; i < total; i += 256)
        local[i] = 0;
    GroupMemoryBarrierWithGroupSync();
    bool inside = id.x < size.x && id.y < size.y;
    float d = inside ? depthMap.Load(int3(id.xy, 0)) : farDepth;
    if (d != farDepth) {
        float2 ndc = float2((id.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (id.y + 0.5) / size.y * 2.0);
        float4 p = mul(float4(ndc, d, 1.0), inverse);
        if (p.w > 0.0) {
            p = float4(p.xyz / p.w, 1.0);
            for (uint c = 0; c < count; ++c) {
                float x = dot(rowX[c], p);
                float y = dot(rowY[c], p);
                float depth = dot(rowDepth[c], p);
                if (x >= 0.0 && y >= 0.0 && x < 32.0 && y < 32.0 && depth >= 0.0 && depth <= span[c]) {
                    uint was;
                    InterlockedMax(local[c * 1024 + (uint)y * 32 + (uint)x], asuint(depth + 1.0), was);
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = lane; j < total; j += 256) {
        uint v = local[j];
        if (v != 0) {
            uint was;
            cells.InterlockedMax(j * 4, v, was);
        }
    }
}
)";

// The air pass: per group of 4 x 4 depth tiles and per eighth of a cascade's air range along the view, the box around that
// piece of the frustum (its four corner rays from the near plane to the group's deepest depth, cut at the slice's view
// depths) in the cascade's cells, raised to the piece's deepest light depth within the map's depths. The same bound as
// ReceiverMask's MarkAir, with eight slices.
constexpr char airSource[] = R"(
Texture2D<float4> tiles : register(t0);
RWByteAddressBuffer cells : register(u0);
cbuffer Params : register(b0) {
    uint2 size;
    uint tileSize;
    uint count;
    uint2 tileGrid;
    uint2 groups;
    row_major float4x4 inverse;
    float4 depthRow;
    float4 rowX[4];
    float4 rowY[4];
    float4 rowDepth[4];
    float4 span;
    float4 airFrom;
    float4 airTo;
    float4 depthEnds;  // x: the near plane's device depth, y: 1 where the depth is reversed (near 1, far 0)
};
// One thread's piece: its cells' box and deepest light depth; false where it marks nothing.
bool Piece(uint3 id, out int x0, out int x1, out int y0, out int y1, out float deep) {
    x0 = 0; x1 = -1; y0 = 0; y1 = -1; deep = 0.0;
    uint slice = id.x % 8;
    uint group = id.x / 8;
    uint c = id.y;
    if (group >= groups.x * groups.y || c >= count || !(airTo[c] > airFrom[c]))
        return false;
    uint c0 = (group % groups.x) * 4, r0 = (group / groups.x) * 4;
    uint c1 = min(c0 + 4, tileGrid.x), r1 = min(r0 + 4, tileGrid.y);
    bool reversed = depthEnds.y > 0.5;
    float hi = reversed ? 1.0 : 0.0;
    bool anySky = false;
    for (uint r = r0; r < r1; ++r) {
        for (uint k = c0; k < c1; ++k) {
            float4 t = tiles.Load(int3(k, r, 0));
            if (t.z > 0.5) anySky = true;
            hi = reversed ? min(hi, t.x) : max(hi, t.y);
        }
    }
    if (anySky) hi = reversed ? 0.0 : 1.0;
    hi = reversed ? max(0.0, hi - 1.2e-7) : min(1.0, hi + 1.2e-7);
    float xs[2] = { 2.0 * c0 * tileSize / size.x - 1.0, 2.0 * min(c1 * tileSize, size.x) / size.x - 1.0 };
    float ys[2] = { 1.0 - 2.0 * r0 * tileSize / size.y, 1.0 - 2.0 * min(r1 * tileSize, size.y) / size.y };
    float3 nearP[4], farP[4];
    float nearZ[4], farZ[4];
    float zA = airTo[c], zB = airFrom[c];
    for (uint ray = 0; ray < 4; ++ray) {
        float x = xs[ray >> 1], y = ys[ray & 1];
        float4 h0 = mul(float4(x, y, depthEnds.x, 1.0), inverse);
        float4 h1 = mul(float4(x, y, hi, 1.0), inverse);
        if (reversed && !(h1.w > 1e-7))
            h1 = mul(float4(x, y, max(hi, 1e-5), 1.0), inverse);
        if (!(h0.w > 0.0) || !(h1.w > 0.0))
            return false;
        nearP[ray] = h0.xyz / h0.w;
        farP[ray] = h1.xyz / h1.w;
        nearZ[ray] = dot(depthRow, float4(nearP[ray], 1.0));
        farZ[ray] = dot(depthRow, float4(farP[ray], 1.0));
        if (!(farZ[ray] > nearZ[ray]))
            return false;
        zA = min(zA, max(airFrom[c], nearZ[ray]));
        zB = max(zB, min(airTo[c], farZ[ray]));
    }
    if (!(zB > zA))
        return false;
    float za = zA + (zB - zA) * slice / 8.0, zb = zA + (zB - zA) * (slice + 1) / 8.0;
    float minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30, deepest = -1e30, shallow = 1e30;
    for (uint q = 0; q < 8; ++q) {
        uint ray = q >> 1;
        float z = (q & 1) ? zb : za;
        float t = saturate((z - nearZ[ray]) / (farZ[ray] - nearZ[ray]));
        float4 p = float4(lerp(nearP[ray], farP[ray], t), 1.0);
        float x = dot(rowX[c], p), y = dot(rowY[c], p), d = dot(rowDepth[c], p);
        minX = min(minX, x);
        maxX = max(maxX, x);
        minY = min(minY, y);
        maxY = max(maxY, y);
        deepest = max(deepest, d);
        shallow = min(shallow, d);
    }
    if (deepest < 0.0 || shallow > span[c])
        return false;
    deep = min(deepest, span[c]);
    x0 = max((int)floor(clamp(minX, -4.0, 36.0)), 0);
    x1 = min((int)floor(clamp(maxX, -4.0, 36.0)), 31);
    y0 = max((int)floor(clamp(minY, -4.0, 36.0)), 0);
    y1 = min((int)floor(clamp(maxY, -4.0, 36.0)), 31);
    return true;
}
// A group's 64 pieces all belong to one cascade (id.y): they raise a group-shared copy of its cells, which is then merged
// into the buffer once per touched cell (global atomics on few addresses serialize on the GPU).
groupshared uint local[1024];
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    for (uint i = lane; i < 1024; i += 64)
        local[i] = 0;
    GroupMemoryBarrierWithGroupSync();
    int x0, x1, y0, y1;
    float deep;
    if (Piece(id, x0, x1, y0, y1, deep)) {
        uint value = asuint(deep + 1.0);
        uint was;
        for (int cy = y0; cy <= y1; ++cy)
            for (int cx = x0; cx <= x1; ++cx)
                InterlockedMax(local[cy * 32 + cx], value, was);
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.y < count) {
        for (uint j = lane; j < 1024; j += 64) {
            uint v = local[j];
            if (v != 0) {
                uint was;
                cells.InterlockedMax((id.y * 1024 + j) * 4, v, was);
            }
        }
    }
}
)";

using CompileFn = W::HRESULT (*)(const void* source, std::size_t size, const char* name, const void* defines, void* include,
                                 const char* entry, const char* target, std::uint32_t flags, std::uint32_t effectFlags,
                                 W::ID3DBlob** code, W::ID3DBlob** errors);
constexpr auto stillDrawing = static_cast<W::HRESULT>(0x887A000Au);  // DXGI_ERROR_WAS_STILL_DRAWING
constexpr std::uint32_t optimizeMost = 1u << 15;                      // D3DCOMPILE_OPTIMIZATION_LEVEL3
constexpr std::uint32_t ringSize = 3;

struct Params {
    std::uint32_t width{}, height{}, tileSize{};
    float farDepth{};
};
static_assert(sizeof(Params) == 16);

struct CellParams {
    std::uint32_t width{}, height{}, count{};
    float farDepth{};
    float inverse[16]{};
    float rowX[4][4]{}, rowY[4][4]{}, rowDepth[4][4]{};
    float span[4]{};
};
static_assert(sizeof(CellParams) == 288);

struct AirParams {
    std::uint32_t width{}, height{}, tileSize{}, count{};
    std::uint32_t columns{}, rows{}, groupsX{}, groupsY{};
    float inverse[16]{};
    float depthRow[4]{};
    float rowX[4][4]{}, rowY[4][4]{}, rowDepth[4][4]{};
    float span[4]{}, airFrom[4]{}, airTo[4]{};
    float depthEnds[4]{};
};
static_assert(sizeof(AirParams) == 368);

struct Slot {
    W::ID3D11Texture2D* staging{};
    W::ID3D11Buffer* cellsStaging{};
    std::uint32_t cellCount{};  // cascades copied into cellsStaging
    bool pending{};             // copied to, not yet read
    Grid info;                  // without the depths
};

// Render thread (Capture) and Shutdown, under gpuLock.
std::mutex gpuLock;
W::ID3D11Device* device = nullptr;  // referenced, to notice a new device
W::ID3D11ComputeShader* shader = nullptr;
W::ID3D11Buffer* params = nullptr;
Params paramsSet{};
W::ID3D11Texture2D* tiles = nullptr;
W::ID3D11UnorderedAccessView* tilesView = nullptr;
std::uint32_t tilesColumns = 0, tilesRows = 0;
std::array<Slot, ringSize> ring{};
std::uint32_t next = 0;  // the slot written next: the oldest
std::uint64_t lastFrame = ~0ull;
bool deviceFailed = false;  // until the device changes
std::vector<std::uint8_t> bytecode, cellBytecode, airBytecode, cellSharedBytecode;
W::ID3D11ComputeShader* cellSharedShader = nullptr;
bool directCells = false;
// Diagnostics: per capture, a disjoint query and timestamps before the tile pass and after each pass, read a few frames late.
struct Timing {
    W::ID3D11Query* disjoint{};
    std::array<W::ID3D11Query*, 4> stamps{};
    bool pending{}, air{};
};
std::array<Timing, 4> timings{};
std::uint32_t timingNext = 0;
bool timingOn = false;
double tileSum = 0.0, cellSum = 0.0, airSum = 0.0;
std::uint32_t timedCaptures = 0;
std::array<std::uint64_t, 5> failures{};  // captures given up, by reason (TakeFailures)
W::ID3D11ComputeShader* airShader = nullptr;
W::ID3D11Buffer* airParams = nullptr;
W::ID3D11ShaderResourceView* tilesInput = nullptr;  // the tile texture, read by the air pass
bool compileTried = false;
W::ID3D11ComputeShader* cellShader = nullptr;
W::ID3D11Buffer* cellParams = nullptr;
W::ID3D11Buffer* cellsBuffer = nullptr;
W::ID3D11UnorderedAccessView* cellsView = nullptr;
bool cellFailed = false;  // the cell pass alone is off until the device changes
bool warnedView = false, warnedBound = false;
Grid scratch;

std::mutex resultLock;
Grid published;
bool hasResult = false;

template <class T>
void Release(T*& object) noexcept {
    if (object) object->Release();
    object = nullptr;
}
void ReleaseTileTargets() noexcept {
    Release(tilesView);
    Release(tilesInput);
    Release(tiles);
    for (auto& slot : ring) {
        Release(slot.staging);
        slot.pending = false;
        slot.cellCount = 0;
    }
    tilesColumns = tilesRows = 0;
}
void ReleaseCellTargets() noexcept {
    Release(cellsView);
    Release(cellsBuffer);
    for (auto& slot : ring) {
        Release(slot.cellsStaging);
        slot.cellCount = 0;
    }
}
void ReleaseDevice() noexcept {
    ReleaseTileTargets();
    ReleaseCellTargets();
    Release(shader);
    Release(params);
    Release(cellShader);
    Release(cellParams);
    Release(airShader);
    Release(airParams);
    Release(cellSharedShader);
    for (auto& t : timings) {
        Release(t.disjoint);
        for (auto& q : t.stamps) Release(q);
        t.pending = false;
    }
    paramsSet = {};
    Release(device);
    deviceFailed = false;
    cellFailed = false;
}

// d3dcompiler_47 is loaded only for this, so the plugin gains no import.
bool Compile() {
    if (!bytecode.empty()) return true;
    if (compileTried) return false;
    compileTried = true;
    auto* module = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!module) {
        logger::warn("Receiver depth: d3dcompiler_47.dll not found");
        return false;
    }
    const auto compile = reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile"));
    const auto build = [compile](const char* source, std::size_t size, const char* name, std::vector<std::uint8_t>& out) {
        W::ID3DBlob* code = nullptr;
        W::ID3DBlob* errors = nullptr;
        const auto result = compile ? compile(source, size, name, nullptr, nullptr, "main", "cs_5_0", optimizeMost, 0, &code, &errors) : -1;
        if (result >= 0 && code) {
            const auto* data = static_cast<const std::uint8_t*>(code->GetBufferPointer());
            out.assign(data, data + code->GetBufferSize());
        } else {
            logger::warn("Receiver depth: shader {} did not compile ({:08X}) {}", name, static_cast<std::uint32_t>(result),
                         errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : std::string());
        }
        Release(code);
        Release(errors);
    };
    build(shaderSource, sizeof(shaderSource) - 1, "ReceiverDepth", bytecode);
    build(cellSource, sizeof(cellSource) - 1, "ReceiverCells", cellBytecode);
    build(airSource, sizeof(airSource) - 1, "ReceiverAir", airBytecode);
    build(cellSharedSource, sizeof(cellSharedSource) - 1, "ReceiverCellsShared", cellSharedBytecode);
    FreeLibrary(module);
    return !bytecode.empty();
}

// When the shader was created: drivers finish compiling it on their own threads, so it is first used half a second later.
std::chrono::steady_clock::time_point shaderSince{};

bool CreateShader() {
    if (deviceFailed) return false;
    if (shader) return true;
    W::D3D11_BUFFER_DESC desc{};
    desc.byteWidth = sizeof(Params);
    desc.usage = W::D3D11_USAGE_DEFAULT;
    desc.bindFlags = W::D3D11_BIND_CONSTANT_BUFFER;
    if (!Compile() || device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, &shader) < 0 ||
        device->CreateBuffer(&desc, nullptr, &params) < 0) {
        Release(shader);
        Release(params);
        deviceFailed = true;
        return false;
    }
    W::D3D11_BUFFER_DESC cellDesc{};
    cellDesc.byteWidth = sizeof(CellParams);
    cellDesc.usage = W::D3D11_USAGE_DEFAULT;
    cellDesc.bindFlags = W::D3D11_BIND_CONSTANT_BUFFER;
    if (cellBytecode.empty() || device->CreateComputeShader(cellBytecode.data(), cellBytecode.size(), nullptr, &cellShader) < 0 ||
        device->CreateBuffer(&cellDesc, nullptr, &cellParams) < 0) {
        Release(cellShader);
        Release(cellParams);
        cellFailed = true;
    }
    if (cellSharedBytecode.empty() ||
        device->CreateComputeShader(cellSharedBytecode.data(), cellSharedBytecode.size(), nullptr, &cellSharedShader) < 0)
        Release(cellSharedShader);
    W::D3D11_BUFFER_DESC airDesc{};
    airDesc.byteWidth = sizeof(AirParams);
    airDesc.usage = W::D3D11_USAGE_DEFAULT;
    airDesc.bindFlags = W::D3D11_BIND_CONSTANT_BUFFER;
    if (airBytecode.empty() || device->CreateComputeShader(airBytecode.data(), airBytecode.size(), nullptr, &airShader) < 0 ||
        device->CreateBuffer(&airDesc, nullptr, &airParams) < 0) {
        Release(airShader);
        Release(airParams);
    }
    shaderSince = std::chrono::steady_clock::now();
    return true;
}

// The cell pass's buffer and its readback copies, once per device.
bool PrepareCells() {
    if (cellFailed || !cellShader) return false;
    if (cellsBuffer) return true;
    W::D3D11_BUFFER_DESC desc{};
    desc.byteWidth = cellCascades * cellsPerCascade * 4;
    desc.usage = W::D3D11_USAGE_DEFAULT;
    desc.bindFlags = W::D3D11_BIND_UNORDERED_ACCESS;
    desc.miscFlags = W::D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    W::D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    view.format = W::DXGI_FORMAT_R32_TYPELESS;
    view.viewDimension = W::D3D11_UAV_DIMENSION_BUFFER;
    view.buffer.numElements = cellCascades * cellsPerCascade;
    view.buffer.flags = W::D3D11_BUFFER_UAV_FLAG_RAW;
    bool ok = device->CreateBuffer(&desc, nullptr, &cellsBuffer) >= 0 && device->CreateUnorderedAccessView(cellsBuffer, &view, &cellsView) >= 0;
    desc.usage = W::D3D11_USAGE_STAGING;
    desc.bindFlags = 0;
    desc.miscFlags = 0;
    desc.cpuAccessFlags = W::D3D11_CPU_ACCESS_READ;
    for (auto& slot : ring) ok = ok && device->CreateBuffer(&desc, nullptr, &slot.cellsStaging) >= 0;
    if (!ok) {
        logger::warn("Receiver depth: could not create the receiver cell buffers");
        Release(cellsView);
        Release(cellsBuffer);
        for (auto& slot : ring) Release(slot.cellsStaging);
        cellFailed = true;
        return false;
    }
    return true;
}

enum class Prep : std::uint8_t { Ready, Warming, Failed };

Prep Prepare(std::uint32_t columns, std::uint32_t rows) {
    if (deviceFailed) return Prep::Failed;
    if (!shader && !CreateShader()) return Prep::Failed;
    if (std::chrono::steady_clock::now() - shaderSince < std::chrono::milliseconds(500)) return Prep::Warming;
    if (tiles && columns == tilesColumns && rows == tilesRows) return Prep::Ready;
    ReleaseTileTargets();
    W::D3D11_TEXTURE2D_DESC desc{};
    desc.width = columns;
    desc.height = rows;
    desc.mipLevels = 1;
    desc.arraySize = 1;
    desc.format = W::DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.sampleDesc.count = 1;
    desc.usage = W::D3D11_USAGE_DEFAULT;
    desc.bindFlags = W::D3D11_BIND_UNORDERED_ACCESS | W::D3D11_BIND_SHADER_RESOURCE;
    W::D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    view.format = desc.format;
    view.viewDimension = W::D3D11_UAV_DIMENSION_TEXTURE2D;
    W::D3D11_SHADER_RESOURCE_VIEW_DESC input{};
    input.format = desc.format;
    input.viewDimension = W::D3D11_SRV_DIMENSION_TEXTURE2D;
    input.texture2D.mipLevels = 1;
    bool ok = device->CreateTexture2D(&desc, nullptr, &tiles) >= 0 && device->CreateUnorderedAccessView(tiles, &view, &tilesView) >= 0 &&
              device->CreateShaderResourceView(tiles, &input, &tilesInput) >= 0;
    desc.usage = W::D3D11_USAGE_STAGING;
    desc.bindFlags = 0;
    desc.cpuAccessFlags = W::D3D11_CPU_ACCESS_READ;
    for (auto& slot : ring) ok = ok && device->CreateTexture2D(&desc, nullptr, &slot.staging) >= 0;
    if (!ok) {
        logger::warn("Receiver depth: could not create its {}x{} tile textures", columns, rows);
        ReleaseTileTargets();
        deviceFailed = true;
        return Prep::Failed;
    }
    tilesColumns = columns;
    tilesRows = rows;
    return Prep::Ready;
}

void Publish(const Grid& info, const W::D3D11_MAPPED_SUBRESOURCE& mapped) {
    auto minDepth = std::move(scratch.minDepth), maxDepth = std::move(scratch.maxDepth);
    auto hasSky = std::move(scratch.hasSky);
    scratch = info;
    const auto count = static_cast<std::size_t>(info.columns) * info.rows;
    minDepth.resize(count);
    maxDepth.resize(count);
    hasSky.resize(count);
    const float sky = info.FarDepth();
    std::uint32_t reachX = 0, reachY = 0;
    bool bottom = false;
    for (std::uint32_t r = 0; r < info.rows; ++r) {
        const auto* row = reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(mapped.data) + static_cast<std::size_t>(r) * mapped.rowPitch);
        const auto rowOffset = static_cast<std::size_t>(r) * info.columns;
        for (std::uint32_t c = 0; c < info.columns; ++c) {
            const float lo = row[4 * c], hi = row[4 * c + 1];
            minDepth[rowOffset + c] = lo;
            maxDepth[rowOffset + c] = hi;
            hasSky[rowOffset + c] = row[4 * c + 2] > 0.5f ? 1 : 0;
            if (lo != sky) {
                reachX = std::max(reachX, c + 1);
                reachY = std::max(reachY, r + 1);
                if (r + 1 == info.rows) bottom = true;
            }
        }
    }
    scratch.minDepth = std::move(minDepth);
    scratch.maxDepth = std::move(maxDepth);
    scratch.hasSky = std::move(hasSky);
    scratch.bottomSpans = bottom;
    scratch.reachColumns = reachX;
    scratch.reachRows = reachY;
    std::scoped_lock guard(resultLock);
    std::swap(published, scratch);
    hasResult = true;
}

// Oldest first, so the newest finished copy is published last. A copy still in flight ends the walk: the newer ones queued
// behind it.
void Harvest(W::ID3D11DeviceContext* context) {
    for (std::uint32_t k = 0; k < ringSize; ++k) {
        auto& slot = ring[(next + k) % ringSize];
        if (!slot.pending) continue;
        slot.info.cellCount = 0;
        if (slot.cellCount && slot.cellsStaging) {
            W::D3D11_MAPPED_SUBRESOURCE cells{};
            const auto read = context->Map(slot.cellsStaging, 0, W::D3D11_MAP_READ, W::D3D11_MAP_FLAG_DO_NOT_WAIT, &cells);
            if (read == stillDrawing) return;
            if (read >= 0 && cells.data) {
                for (std::uint32_t c = 0; c < slot.cellCount; ++c)
                    std::memcpy(slot.info.cells[c].data(), static_cast<const std::uint8_t*>(cells.data) + c * cellsPerCascade * 4, cellsPerCascade * 4);
                slot.info.cellCount = slot.cellCount;
            }
            if (read >= 0) context->Unmap(slot.cellsStaging, 0);
        }
        W::D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto result = context->Map(slot.staging, 0, W::D3D11_MAP_READ, W::D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (result == stillDrawing) return;
        slot.pending = false;
        if (result < 0) continue;
        if (mapped.data) Publish(slot.info, mapped);
        context->Unmap(slot.staging, 0);
    }
}

// The texture behind the view (still owned by the view), or null when it cannot be read as one 2D depth image covering
// width x height.
W::ID3D11Resource* Readable(W::ID3D11ShaderResourceView* depth, std::uint32_t width, std::uint32_t height) {
    W::D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    depth->GetDesc(&view);
    bool ok = view.viewDimension == W::D3D11_SRV_DIMENSION_TEXTURE2D;
    switch (view.format) {
    case W::DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case W::DXGI_FORMAT_R32_FLOAT:
    case W::DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case W::DXGI_FORMAT_R16_UNORM:
        break;
    default:
        ok = false;
    }
    W::ID3D11Resource* resource = nullptr;
    if (ok) depth->GetResource(&resource);
    if (resource) {
        W::D3D11_TEXTURE2D_DESC desc{};
        static_cast<W::ID3D11Texture2D*>(resource)->GetDesc(&desc);
        resource->Release();
        const auto mip = view.texture2D.mostDetailedMip;
        if (std::max(desc.width >> mip, 1u) < width || std::max(desc.height >> mip, 1u) < height) resource = nullptr;
    }
    if (!resource && !warnedView) {
        warnedView = true;
        logger::warn("Receiver depth: cannot read the depth view (format {}, dimension {}) as {}x{}", static_cast<int>(view.format),
                     static_cast<int>(view.viewDimension), width, height);
    }
    return resource;
}

// A view of a depth buffer bound for writing reads as nothing in a compute shader.
bool BoundForWriting(W::ID3D11DeviceContext* context, W::ID3D11Resource* resource) {
    W::ID3D11DepthStencilView* target = nullptr;
    context->OMGetRenderTargets(0, nullptr, &target);
    if (!target) return false;
    W::ID3D11Resource* bound = nullptr;
    target->GetResource(&bound);
    W::D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
    target->GetDesc(&desc);
    target->Release();
    if (bound) bound->Release();
    const bool writing = bound == resource && !(desc.flags & W::D3D11_DSV_READ_ONLY_DEPTH);
    if (writing && !warnedBound) {
        warnedBound = true;
        logger::warn("Receiver depth: the depth buffer is bound for writing at the capture; skipped");
    }
    return writing;
}

// Saves the context's compute slot 0 state once across all capture passes and puts it back on scope exit.
struct ComputeStateGuard {
    W::ID3D11DeviceContext* context;
    W::ID3D11ComputeShader* oldShader{};
    W::ID3D11ShaderResourceView* oldView{};
    W::ID3D11UnorderedAccessView* oldTarget{};
    W::ID3D11Buffer* oldParams{};
    explicit ComputeStateGuard(W::ID3D11DeviceContext* c) noexcept : context(c) {
        context->CSGetShader(&oldShader, nullptr, nullptr);
        context->CSGetShaderResources(0, 1, &oldView);
        context->CSGetUnorderedAccessViews(0, 1, &oldTarget);
        context->CSGetConstantBuffers(0, 1, &oldParams);
    }
    ~ComputeStateGuard() {
        const std::uint32_t keepCount = ~0u;
        context->CSSetShader(oldShader, nullptr, 0);
        context->CSSetShaderResources(0, 1, &oldView);
        context->CSSetUnorderedAccessViews(0, 1, &oldTarget, &keepCount);
        context->CSSetConstantBuffers(0, 1, &oldParams);
        Release(oldShader);
        Release(oldView);
        Release(oldTarget);
        Release(oldParams);
    }
};

void Dispatch(W::ID3D11DeviceContext* context, W::ID3D11ComputeShader* program, W::ID3D11ShaderResourceView* input,
              W::ID3D11UnorderedAccessView* output, W::ID3D11Buffer* constants, std::uint32_t x, std::uint32_t y) {
    context->CSSetShader(program, nullptr, 0);
    context->CSSetShaderResources(0, 1, &input);
    context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch(x, y, 1);
}
}  // namespace

namespace {
// The oldest timing slot, read if its queries have finished (without waiting), then begun again; null when its queries
// are still in flight or cannot be made.
Timing* StartTiming(W::ID3D11DeviceContext* context) {
    auto& t = timings[timingNext];
    if (!t.disjoint) {
        W::D3D11_QUERY_DESC desc{W::D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        bool ok = device->CreateQuery(&desc, &t.disjoint) >= 0;
        desc.query = W::D3D11_QUERY_TIMESTAMP;
        for (auto& q : t.stamps) ok = ok && device->CreateQuery(&desc, &q) >= 0;
        if (!ok) {
            Release(t.disjoint);
            for (auto& q : t.stamps) Release(q);
            return nullptr;
        }
    }
    if (t.pending) {
        W::D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        if (context->GetData(t.disjoint, &clock, sizeof(clock), W::D3D11_ASYNC_GETDATA_DONOTFLUSH) != 0) return nullptr;
        std::array<std::uint64_t, 4> at{};
        for (std::size_t k = 0; k < at.size(); ++k)
            if (context->GetData(t.stamps[k], &at[k], sizeof(at[k]), W::D3D11_ASYNC_GETDATA_DONOTFLUSH) != 0) return nullptr;
        t.pending = false;
        if (!clock.disjoint && clock.frequency) {
            const double ms = 1000.0 / static_cast<double>(clock.frequency);
            tileSum += static_cast<double>(at[1] - at[0]) * ms;
            cellSum += static_cast<double>(at[2] - at[1]) * ms;
            if (t.air) airSum += static_cast<double>(at[3] - at[2]) * ms;
            ++timedCaptures;
        }
    }
    timingNext = (timingNext + 1) % static_cast<std::uint32_t>(timings.size());
    t.air = false;
    context->Begin(t.disjoint);
    return &t;
}
}  // namespace

void SetTiming(bool on) {
    std::scoped_lock guard(gpuLock);
    timingOn = on;
}
void SetDirectCells(bool on) {
    std::scoped_lock guard(gpuLock);
    directCells = on;
}
std::array<std::uint64_t, 5> TakeFailures() {
    std::scoped_lock guard(gpuLock);
    const auto taken = failures;
    failures = {};
    return taken;
}
void TakeGpuTimes(double& tile, double& cells, double& air, std::uint32_t& captures) {
    std::scoped_lock guard(gpuLock);
    captures = timedCaptures;
    tile = timedCaptures ? tileSum / timedCaptures : 0.0;
    cells = timedCaptures ? cellSum / timedCaptures : 0.0;
    air = timedCaptures ? airSum / timedCaptures : 0.0;
    tileSum = cellSum = airSum = 0.0;
    timedCaptures = 0;
}

void Warm(W::ID3D11DeviceContext* context) {
    if (!context) return;
    std::scoped_lock guard(gpuLock);
    if (shader || deviceFailed) return;
    W::ID3D11Device* current = nullptr;
    context->GetDevice(&current);
    if (!current) return;
    if (current != device) {
        ReleaseDevice();
        device = current;
    } else {
        current->Release();
    }
    CreateShader();
}

void Capture(W::ID3D11DeviceContext* context, W::ID3D11ShaderResourceView* depth, std::uint32_t width, std::uint32_t height,
             const float viewProj[16], std::uint64_t frame, const double origin[3], bool reversed, const CellViews* cells) {
    if (!context || !depth || !viewProj || width == 0 || height == 0) return;
    std::scoped_lock guard(gpuLock);
    if (frame == lastFrame) return;
    W::ID3D11Device* current = nullptr;
    context->GetDevice(&current);
    if (!current) {
        ++failures[0];
        return;
    }
    if (current != device) {
        ReleaseDevice();
        device = current;  // keeps the reference GetDevice added
    } else {
        current->Release();
    }
    Harvest(context);

    Grid info;
    info.frame = frame;
    info.width = width;
    info.height = height;
    info.tileSize = TileSize(width, height);
    info.columns = (width + info.tileSize - 1) / info.tileSize;
    info.rows = (height + info.tileSize - 1) / info.tileSize;
    info.reversed = reversed;
    for (std::size_t i = 0; i < 16; ++i) info.viewProj[i] = viewProj[i];
    if (!Invert(info.viewProj, info.inverse)) {
        ++failures[1];
        return;
    }
    if (origin) info.origin = {origin[0], origin[1], origin[2]};

    auto* resource = Readable(depth, width, height);
    if (!resource) {
        ++failures[2];
        return;
    }
    if (BoundForWriting(context, resource)) {
        ++failures[3];
        return;
    }
    const auto prep = Prepare(info.columns, info.rows);
    if (prep != Prep::Ready) {
        if (prep == Prep::Failed) ++failures[4];
        return;
    }
    const Params set{width, height, info.tileSize, info.FarDepth()};
    if (std::memcmp(&set, &paramsSet, sizeof(Params)) != 0) {
        context->UpdateSubresource(params, 0, nullptr, &set, 0, 0);
        paramsSet = set;
    }
    Timing* timing = timingOn ? StartTiming(context) : nullptr;
    auto& slot = ring[next];
    slot.cellCount = 0;
    slot.info.cellsHaveAir = false;
    {
        ComputeStateGuard csGuard(context);
        if (timing) context->End(timing->stamps[0]);
        Dispatch(context, shader, depth, tilesView, params, info.columns, info.rows);
        if (timing) context->End(timing->stamps[1]);
        // Unbind tilesView before copying tiles or reading it via tilesInput in the air pass.
        W::ID3D11UnorderedAccessView* noUav = nullptr;
        context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        context->CopyResource(slot.staging, tiles);
        if (cells && cells->count && PrepareCells()) {
            CellParams cellSet{width, height, std::min(cells->count, cellCascades), info.FarDepth()};
            for (std::size_t i = 0; i < 16; ++i) cellSet.inverse[i] = static_cast<float>(info.inverse[i]);
            for (std::uint32_t c = 0; c < cellSet.count; ++c) {
                const auto& v = cells->views[c];
                std::memcpy(cellSet.rowX[c], v.rowX.data(), sizeof(cellSet.rowX[c]));
                std::memcpy(cellSet.rowY[c], v.rowY.data(), sizeof(cellSet.rowY[c]));
                std::memcpy(cellSet.rowDepth[c], v.rowDepth.data(), sizeof(cellSet.rowDepth[c]));
                cellSet.span[c] = v.span;
            }
            context->UpdateSubresource(cellParams, 0, nullptr, &cellSet, 0, 0);
            const std::uint32_t zero[4]{};
            context->ClearUnorderedAccessViewUint(cellsView, zero);
            if (cellSharedShader && !directCells)
                Dispatch(context, cellSharedShader, depth, cellsView, cellParams, (width + 15) / 16, (height + 15) / 16);
            else
                Dispatch(context, cellShader, depth, cellsView, cellParams, (width + 7) / 8, (height + 7) / 8);
            if (timing) context->End(timing->stamps[2]);
            bool anyAir = false;
            for (std::uint32_t c = 0; c < cellSet.count; ++c) anyAir = anyAir || cells->views[c].airTo > cells->views[c].airFrom;
            if (anyAir && airShader && airParams && tilesInput) {
                AirParams air{width, height, info.tileSize, cellSet.count, info.columns, info.rows, (info.columns + 3) / 4, (info.rows + 3) / 4};
                std::memcpy(air.inverse, cellSet.inverse, sizeof(air.inverse));
                // A camera-relative point's view depth: the w column of the view-projection (row vectors).
                air.depthRow[0] = static_cast<float>(info.viewProj[3]);
                air.depthRow[1] = static_cast<float>(info.viewProj[7]);
                air.depthRow[2] = static_cast<float>(info.viewProj[11]);
                air.depthRow[3] = static_cast<float>(info.viewProj[15]);
                std::memcpy(air.rowX, cellSet.rowX, sizeof(air.rowX));
                std::memcpy(air.rowY, cellSet.rowY, sizeof(air.rowY));
                std::memcpy(air.rowDepth, cellSet.rowDepth, sizeof(air.rowDepth));
                std::memcpy(air.span, cellSet.span, sizeof(air.span));
                air.depthEnds[0] = reversed ? 1.0f : 0.0f;
                air.depthEnds[1] = reversed ? 1.0f : 0.0f;
                for (std::uint32_t c = 0; c < cellSet.count; ++c) {
                    air.airFrom[c] = cells->views[c].airFrom;
                    air.airTo[c] = cells->views[c].airTo;
                }
                context->UpdateSubresource(airParams, 0, nullptr, &air, 0, 0);
                const std::uint32_t threads = air.groupsX * air.groupsY * 8;
                Dispatch(context, airShader, tilesInput, cellsView, airParams, (threads + 63) / 64, cellSet.count);
                slot.info.cellsHaveAir = true;
                if (timing) timing->air = true;
            }
            if (timing) context->End(timing->stamps[3]);
            context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
            context->CopyResource(slot.cellsStaging, cellsBuffer);
            slot.cellCount = cellSet.count;
        }
    }
    if (timing) {
        if (!slot.cellCount) {
            context->End(timing->stamps[2]);
            context->End(timing->stamps[3]);
        }
        context->End(timing->disjoint);
        timing->pending = true;
    }
    const bool hadAir = slot.info.cellsHaveAir;
    slot.info = std::move(info);
    slot.info.cellsHaveAir = hadAir && slot.cellCount;
    slot.pending = true;
    next = (next + 1) % ringSize;
    lastFrame = frame;
}

std::uint64_t LatestFrame() noexcept {
    std::scoped_lock guard(resultLock);
    return hasResult ? published.frame : 0;
}

bool Latest(Grid& out, bool includeTileDepths) {
    std::scoped_lock guard(resultLock);
    if (!hasResult) return false;
    if (includeTileDepths) {
        out = published;
        return true;
    }
    out.frame = published.frame;
    out.width = published.width;
    out.height = published.height;
    out.tileSize = published.tileSize;
    out.columns = published.columns;
    out.rows = published.rows;
    out.reversed = published.reversed;
    out.viewProj = published.viewProj;
    out.inverse = published.inverse;
    out.origin = published.origin;
    out.bottomSpans = published.bottomSpans;
    out.reachColumns = published.reachColumns;
    out.reachRows = published.reachRows;
    out.cellCount = published.cellCount;
    out.cellsHaveAir = published.cellsHaveAir;
    for (std::uint32_t c = 0; c < published.cellCount && c < cellCascades; ++c) out.cells[c] = published.cells[c];
    return true;
}

void Shutdown() {
    {
        std::scoped_lock guard(gpuLock);
        ReleaseDevice();
        lastFrame = ~0ull;
        scratch = {};
    }
    std::scoped_lock guard(resultLock);
    published = {};
    hasResult = false;
}
}  // namespace fss::receivers
