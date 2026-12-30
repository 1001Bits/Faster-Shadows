// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "FrameClock.h"
#include "GpuTimer.h"
#include "SunCascades.h"

#include "Patch.h"

#include <Windows.h>

namespace fss::frames {
namespace {
using PresentFn = HRESULT (*)(REX::W32::IDXGISwapChain* self, std::uint32_t sync, std::uint32_t flags);

std::mutex installLock;
std::atomic<bool> installed{false};
PresentFn originalPresent = nullptr;
std::atomic<FrameResult> callback{nullptr};
std::atomic<std::uint32_t> tag{0};
std::int64_t lastEntry = 0;
double lastFrameMs = 0.0;
std::atomic<double> waitShare{-1.0};
std::atomic<std::uint64_t> presents{0};

std::int64_t Now() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double TicksPerMs() noexcept {
    static const double perMs = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000.0;
    }();
    return perMs;
}

REX::W32::IDXGISwapChain* GameSwapChain() noexcept {
    auto* window = RE::BSGraphics::Renderer::GetCurrentRenderWindow();
    return window ? window->swapChain : nullptr;
}

// Shares its vtable with every swap chain of the same class: only the game's own presents count.
HRESULT PresentThunk(REX::W32::IDXGISwapChain* self, std::uint32_t sync, std::uint32_t flags) {
    if (self != GameSwapChain()) return originalPresent(self, sync, flags);
    const auto entry = Now();
    const auto frameTag = tag.exchange(0, std::memory_order_relaxed);
    if (lastEntry) {
        lastFrameMs = static_cast<double>(entry - lastEntry) / TicksPerMs();
        if (const auto cb = callback.load(std::memory_order_acquire)) cb(frameTag, lastFrameMs);
    }
    lastEntry = entry;
    presents.fetch_add(1, std::memory_order_relaxed);
    sun::ApplyAccumulateFirst();
    gpu::FrameEnd();
    const auto presentStart = Now();
    const auto result = originalPresent(self, sync, flags);
    if (lastFrameMs > 0.0 && lastFrameMs < 250.0) {
        const double inside = std::min(static_cast<double>(Now() - presentStart) / TicksPerMs() / lastFrameMs, 1.0);
        const double was = waitShare.load(std::memory_order_relaxed);
        waitShare.store(was < 0.0 ? inside : was + (inside - was) / 120.0, std::memory_order_relaxed);  // ~2 s at 60 FPS
    }
    return result;
}
}  // namespace

bool Install() {
    if (installed.load(std::memory_order_acquire)) return true;
    std::scoped_lock guard(installLock);
    if (installed.load(std::memory_order_relaxed)) return true;
    auto* swapChain = GameSwapChain();
    if (!swapChain) return false;
    auto* slot = *reinterpret_cast<std::uintptr_t**>(swapChain) + 8;  // IDXGISwapChain::Present
    originalPresent = reinterpret_cast<PresentFn>(*slot);
    REL::safe_write(reinterpret_cast<std::uintptr_t>(slot), reinterpret_cast<std::uintptr_t>(&PresentThunk));
    installed.store(true, std::memory_order_release);
    logger::info("Frame clock installed: Present chained in its vtable (was {} in {})", reinterpret_cast<const void*>(originalPresent),
                 patch::ModuleOf(reinterpret_cast<std::uintptr_t>(originalPresent)));
    return true;
}

bool Installed() noexcept { return installed.load(std::memory_order_acquire); }
void SetCallback(FrameResult result) noexcept { callback.store(result, std::memory_order_release); }
void Tag(std::uint32_t value) noexcept { tag.fetch_or(value, std::memory_order_relaxed); }  // several features tag one frame
double WaitShare() noexcept { return waitShare.load(std::memory_order_relaxed); }
std::uint64_t Count() noexcept { return presents.load(std::memory_order_relaxed); }
}  // namespace fss::frames
