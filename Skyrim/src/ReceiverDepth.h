// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace REX::W32 {
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
}  // namespace REX::W32

// Receiver depth for shadow caster culling, after Bittner, Mattausch, Silvennoinen and Wimmer, "Shadow Caster Culling for
// Efficient Shadow Mapping" (I3D 2011): the main view's depth buffer, reduced on the GPU to a grid of tiles that each hold
// the nearest and deepest depth of their pixels, and read back without waiting, two or three frames late.
namespace fss::receivers {
// Row-major with row vectors, as DirectXMath and the engine keep them: out = in * m, the translation in m[12..14].
using Matrix = std::array<double, 16>;

inline bool Invert(const Matrix& m, Matrix& out) noexcept {
    const double s0 = m[0] * m[5] - m[4] * m[1], s1 = m[0] * m[6] - m[4] * m[2], s2 = m[0] * m[7] - m[4] * m[3];
    const double s3 = m[1] * m[6] - m[5] * m[2], s4 = m[1] * m[7] - m[5] * m[3], s5 = m[2] * m[7] - m[6] * m[3];
    const double c0 = m[8] * m[13] - m[12] * m[9], c1 = m[8] * m[14] - m[12] * m[10], c2 = m[8] * m[15] - m[12] * m[11];
    const double c3 = m[9] * m[14] - m[13] * m[10], c4 = m[9] * m[15] - m[13] * m[11], c5 = m[10] * m[15] - m[14] * m[11];
    const double det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
    if (!std::isfinite(det) || det == 0.0) return false;
    const double k = 1.0 / det;
    out = {(m[5] * c5 - m[6] * c4 + m[7] * c3) * k,   (-m[1] * c5 + m[2] * c4 - m[3] * c3) * k,
           (m[13] * s5 - m[14] * s4 + m[15] * s3) * k, (-m[9] * s5 + m[10] * s4 - m[11] * s3) * k,
           (-m[4] * c5 + m[6] * c2 - m[7] * c1) * k,  (m[0] * c5 - m[2] * c2 + m[3] * c1) * k,
           (-m[12] * s5 + m[14] * s2 - m[15] * s1) * k, (m[8] * s5 - m[10] * s2 + m[11] * s1) * k,
           (m[4] * c4 - m[5] * c2 + m[7] * c0) * k,   (-m[0] * c4 + m[1] * c2 - m[3] * c0) * k,
           (m[12] * s4 - m[13] * s2 + m[15] * s0) * k, (-m[8] * s4 + m[9] * s2 - m[11] * s0) * k,
           (-m[4] * c3 + m[5] * c1 - m[6] * c0) * k,  (m[0] * c3 - m[1] * c1 + m[2] * c0) * k,
           (-m[12] * s3 + m[13] * s1 - m[14] * s0) * k, (m[8] * s3 - m[9] * s1 + m[10] * s0) * k};
    for (const double v : out)
        if (!std::isfinite(v)) return false;
    return true;
}

inline constexpr std::uint32_t maxColumns = 256;
// Tiles of about 30 pixels at 1080p: a grid of about 64 x 36 at any 16:9 size.
inline std::uint32_t TileSize(std::uint32_t width, std::uint32_t height) noexcept {
    const auto tile = std::max<std::uint32_t>(8, (height + 18) / 36);
    return std::max(tile, (width + maxColumns - 1) / maxColumns);
}

inline constexpr std::uint32_t cellCascades = 4, cellsPerSide = 32, cellsPerCascade = cellsPerSide * cellsPerSide;

// One cascade's light space as the cell pass applies it to a position relative to the grid's origin (x, y, z, 1): its
// cell's x and y (0 to cellsPerSide), and its light depth past the cascade map's near end (a receiver from 0 to span).
struct CellView {
    std::array<float, 4> rowX{}, rowY{}, rowDepth{};
    float span{};
    // The air seen between these view depths (game units) counts as receivers too (volumetric lighting samples it); none
    // unless airTo > airFrom.
    float airFrom{}, airTo{};
};
struct CellViews {
    std::uint32_t count{};  // at most cellCascades
    std::array<CellView, cellCascades> views{};
};

struct Grid {
    std::uint64_t frame{};                        // the frame number given to the Capture it came from
    std::uint32_t width{}, height{};              // the depth area read, in pixels
    std::uint32_t tileSize{}, columns{}, rows{};  // tiles at the right and bottom are cut by the edge
    bool reversed{};                              // false: near 0, far 1, as Skyrim SE draws
    Matrix viewProj{}, inverse{};                 // the main camera's of that frame
    std::array<double, 3> origin{};               // world position the matrices' space is relative to
    // Per tile, row by row: the nearest and deepest device depth of its pixels. Sky pixels (at the far plane) are left out;
    // a tile of only sky holds the far depth in both. hasSky[i] is 1 when the tile held any sky pixel (for air tracing).
    std::vector<float> minDepth, maxDepth;
    std::vector<std::uint8_t> hasSky;
    // Computed once at readback: whether the bottom row of tiles held non-sky geometry, and how far non-sky reached.
    bool bottomSpans{};
    std::uint32_t reachColumns{}, reachRows{};
    // From the cell pass, per cascade of the CellViews given to Capture, per cell (row by row): 1 + the deepest receiver's
    // light depth past the map's near end; 0 where no pixel landed. cellCount 0: no cell pass.
    std::uint32_t cellCount{};
    bool cellsHaveAir{};  // the air pass ran: the cells hold the air of every view that asked for it
    std::array<std::array<float, cellsPerCascade>, cellCascades> cells{};
    [[nodiscard]] float FarDepth() const noexcept { return reversed ? 0.0f : 1.0f; }
};

// Once per frame on the render thread, after the main scene's depth is final and while the depth buffer is not bound for
// writing. depth: a 2D view of it (R24_UNORM_X8_TYPELESS, R32_FLOAT); width and height: the area drawn, from the top left.
// viewProj: that frame's camera, laid out as Matrix; origin: the world position its space is relative to (null: none).
// cells: the cascades whose receiver cells the GPU fills from every depth pixel (null: none).
void Capture(REX::W32::ID3D11DeviceContext* context, REX::W32::ID3D11ShaderResourceView* depth, std::uint32_t width,
             std::uint32_t height, const float viewProj[16], std::uint64_t frame, const double origin[3] = nullptr,
             bool reversed = false, const CellViews* cells = nullptr);
// Frame number of the newest finished readback (0 while there is none). Any thread.
std::uint64_t LatestFrame() noexcept;
// The newest finished readback; false while there is none. When includeTileDepths is false, omits minDepth/maxDepth/hasSky
// (avoiding per-frame vector copies when GPU cells + air are used). Any thread.
bool Latest(Grid& out, bool includeTileDepths = true);
// Compiles and creates the shader ahead of the first Capture (at the main menu), so the game never waits for it.
void Warm(REX::W32::ID3D11DeviceContext* context);
// Diagnostics: GPU time of the capture's passes, measured with timestamp queries while on (read a few frames late).
void SetTiming(bool on);
// The mean GPU milliseconds per capture of the tile, cell and air passes since the last call, and how many captures.
void TakeGpuTimes(double& tile, double& cells, double& air, std::uint32_t& captures);
// Diagnostics: captures given up since the last call, by reason: no device, matrix not invertible, depth not readable as one
// 2D image, depth bound for writing, buffers not made.
std::array<std::uint64_t, 5> TakeFailures();
// The cell pass with one global atomic per pixel and cascade (the earlier form), for comparison.
void SetDirectCells(bool on);
// Releases every GPU object and forgets the last readback.
void Shutdown();
}  // namespace fss::receivers
