// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "GpuTimer.h"

#include <Windows.h>

#include <mutex>

namespace fss::gpu {
namespace {
namespace W = REX::W32;

constexpr std::uint32_t maxMaps = 96;  // shadow map renders timed per frame (sun cascades, volumetric passes, lamps)

struct Frame {
    W::ID3D11Query* disjoint{};
    W::ID3D11Query* begin{};  // the frame's start, right after the previous Present
    W::ID3D11Query* end{};  // the frame's end, at Present
    std::array<W::ID3D11Query*, maxMaps * 2> maps{};
    std::array<bool, maxMaps> lamp{};
    std::uint32_t used{};
    bool open{}, mapOpen{}, pending{}, afterGap{};
};

std::array<Frame, 6> frames{};
std::size_t current = 0;
bool enabled = false, broken = false, gap = true;
std::atomic<std::uint32_t> renderThread{0};
W::ID3D11Device* device = nullptr;
std::uint64_t lastEnd = 0, lastFrequency = 0;
bool haveLastEnd = false;
std::mutex totalsLock;
double shadowSum = 0.0, lampSum = 0.0, lampMapSum = 0.0, frameSum = 0.0, busySum = 0.0;
std::uint32_t shadowFrames = 0, frameSpans = 0, untimedMaps = 0;

W::ID3D11DeviceContext* Context() noexcept {
    auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
    return renderer ? renderer->GetRuntimeData().context : nullptr;
}

// The thread that presents owns the queries (the immediate context is not free-threaded); it is read at every Present, so
// a game that presents its menus from one thread and the world from another is followed.
bool OnRenderThread() noexcept {
    const auto id = renderThread.load(std::memory_order_relaxed);
    return id && id == GetCurrentThreadId();
}

bool Create(W::ID3D11DeviceContext* context, Frame& f) noexcept {
    if (!device) context->GetDevice(&device);
    if (!device) return false;
    W::D3D11_QUERY_DESC desc{W::D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    if (device->CreateQuery(&desc, &f.disjoint) < 0) return false;
    desc.query = W::D3D11_QUERY_TIMESTAMP;
    if (device->CreateQuery(&desc, &f.end) < 0 || device->CreateQuery(&desc, &f.begin) < 0) return false;
    for (auto& q : f.maps)
        if (device->CreateQuery(&desc, &q) < 0) return false;
    return true;
}

// Begins timing the current frame unless it already is, or its slot is still in flight (that frame then goes untimed).
bool Open(W::ID3D11DeviceContext* context) noexcept {
    auto& f = frames[current];
    if (f.open) return true;
    if (f.pending) {
        gap = true;
        return false;
    }
    if (!f.disjoint && !Create(context, f)) {
        broken = true;
        return false;
    }
    context->Begin(f.disjoint);
    context->End(f.begin);
    f.used = 0;
    f.open = true;
    f.mapOpen = false;
    f.afterGap = gap;
    gap = false;
    return true;
}

bool Read(W::ID3D11DeviceContext* context, W::ID3D11Query* query, std::uint64_t& value) noexcept {
    return context->GetData(query, &value, sizeof(value), W::D3D11_ASYNC_GETDATA_DONOTFLUSH) == 0;
}

// Reads the finished frames, oldest first; stops at the first still in flight to keep their order.
void Harvest(W::ID3D11DeviceContext* context) noexcept {
    for (std::size_t k = 1; k <= frames.size(); ++k) {
        auto& f = frames[(current + k) % frames.size()];
        if (!f.pending) continue;
        W::D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        if (context->GetData(f.disjoint, &clock, sizeof(clock), W::D3D11_ASYNC_GETDATA_DONOTFLUSH) != 0) return;
        std::uint64_t end = 0, begin = 0;
        if (!Read(context, f.end, end) || !Read(context, f.begin, begin)) return;
        std::uint64_t shadow = 0, lamp = 0;
        std::uint32_t lampMaps = 0;
        for (std::uint32_t m = 0; m < f.used; ++m) {
            std::uint64_t from = 0, to = 0;
            if (!Read(context, f.maps[2 * m], from) || !Read(context, f.maps[2 * m + 1], to)) return;
            if (to > from) {
                shadow += to - from;
                if (f.lamp[m]) {
                    lamp += to - from;
                    ++lampMaps;
                }
            }
        }
        f.pending = false;
        if (f.afterGap) haveLastEnd = false;
        if (clock.disjoint || !clock.frequency) {
            haveLastEnd = false;
            continue;
        }
        const double toMs = 1000.0 / static_cast<double>(clock.frequency);
        std::scoped_lock guard(totalsLock);
        shadowSum += static_cast<double>(shadow) * toMs;
        lampSum += static_cast<double>(lamp) * toMs;
        lampMapSum += lampMaps;
        if (end > begin) busySum += static_cast<double>(end - begin) * toMs;
        ++shadowFrames;
        if (haveLastEnd && lastFrequency == clock.frequency && end > lastEnd) {
            frameSum += static_cast<double>(end - lastEnd) * toMs;
            ++frameSpans;
        }
        lastEnd = end;
        lastFrequency = clock.frequency;
        haveLastEnd = true;
    }
}
}  // namespace

void Enable(bool on) noexcept { enabled = on; }

void MapBegin(bool lamp) noexcept {
    if (!enabled || broken) return;
    if (!OnRenderThread()) {
        std::scoped_lock guard(totalsLock);
        ++untimedMaps;
        return;
    }
    auto* context = Context();
    if (!context || !Open(context)) return;
    auto& f = frames[current];
    if (f.mapOpen || f.used >= maxMaps) return;
    context->End(f.maps[2 * f.used]);
    f.lamp[f.used] = lamp;
    f.mapOpen = true;
}

void MapEnd() noexcept {
    if (!enabled || broken || !OnRenderThread()) return;
    auto* context = Context();
    auto& f = frames[current];
    if (!context || !f.open || !f.mapOpen) return;
    context->End(f.maps[2 * f.used + 1]);
    ++f.used;
    f.mapOpen = false;
}

void FrameEnd() noexcept {
    if (!enabled || broken) return;
    auto* context = Context();
    if (!context) return;
    const auto id = GetCurrentThreadId();
    if (renderThread.load(std::memory_order_relaxed) != id) {  // presenting from another thread now: close any dangling query and reset
        renderThread.store(id, std::memory_order_relaxed);
        for (auto& f : frames) {
            if (f.open && f.disjoint) context->End(f.disjoint);
            f.open = f.mapOpen = false;
        }
        gap = true;
    }
    auto& f = frames[current];
    if (f.open) {
        if (f.mapOpen) {
            context->End(f.maps[2 * f.used + 1]);
            ++f.used;
            f.mapOpen = false;
        }
        context->End(f.end);
        context->End(f.disjoint);
        f.open = false;
        f.pending = true;
        current = (current + 1) % frames.size();
    } else {
        gap = true;
    }
    Harvest(context);
    Open(context);
}

Totals Take() noexcept {
    std::scoped_lock guard(totalsLock);
    Totals t{shadowFrames ? shadowSum / shadowFrames : 0.0, shadowFrames ? lampSum / shadowFrames : 0.0,
             shadowFrames ? lampMapSum / shadowFrames : 0.0, frameSpans ? frameSum / frameSpans : 0.0,
             shadowFrames ? busySum / shadowFrames : 0.0, untimedMaps, shadowFrames};
    shadowSum = lampSum = lampMapSum = frameSum = busySum = 0.0;
    shadowFrames = frameSpans = untimedMaps = 0;
    return t;
}
}  // namespace fss::gpu
