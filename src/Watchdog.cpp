// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "Watchdog.h"
#include <TlHelp32.h>

namespace fps::watchdog {
namespace {
std::uint32_t limitMs = 0;
WorkerProbe probe = nullptr;
const F4SE::TaskInterface* tasks = nullptr;
DWORD mainThread = 0;  // the process's first thread (InitialThread), found when the watchdog starts
std::atomic<bool> pending{false};
std::atomic<std::uint64_t> postedAt{0};   // when the heartbeat task now waiting was posted (unbiased ms)
std::atomic<bool> stopping{false};
std::atomic<HANDLE> stopEvent{nullptr};

// Unbiased monotonic milliseconds that exclude system sleep/hibernate (S3 / Modern Standby).
std::uint64_t UnbiasedNowMs() noexcept {
    ULONGLONG ticks = 0;
    if (QueryUnbiasedInterruptTime(&ticks)) return ticks / 10'000ull;
    return GetTickCount64();
}

bool WaitStop(DWORD ms) noexcept {
    if (stopping.load(std::memory_order_acquire)) return true;
    const HANDLE ev = stopEvent.load(std::memory_order_acquire);
    if (ev) return WaitForSingleObject(ev, ms) == WAIT_OBJECT_0;
    Sleep(ms);
    return stopping.load(std::memory_order_acquire);
}

// A thread's state, copied while it is suspended: its instruction and the first 4 KiB of its stack.
struct Snapshot {
    bool ok{};
    std::uint64_t rip{};
    std::array<std::uint64_t, 512> stack{};
    std::size_t words{};
};

Snapshot Capture(DWORD id) noexcept {
    Snapshot shot;
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
    if (!thread) return shot;
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        // Nothing here may allocate, log or take a lock the suspended thread could hold.
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(thread, &context)) {
            shot.ok = true;
            shot.rip = context.Rip;
            // Page by page: the read stops at the first page that is not readable (the stack's top).
            auto address = static_cast<std::uintptr_t>(context.Rsp);
            constexpr std::size_t chunk = 512;
            for (std::size_t offset = 0; offset < sizeof(shot.stack); offset += chunk) {
                SIZE_T read = 0;
                const BOOL ok = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address + offset),
                                                  reinterpret_cast<std::byte*>(shot.stack.data()) + offset, chunk, &read);
                shot.words += read / sizeof(std::uint64_t);
                if (!ok || read != chunk) break;
            }
        }
        ResumeThread(thread);
    }
    CloseHandle(thread);
    return shot;
}

// "module+0xoffset" for an address in executable code of a loaded module, or empty.
std::string Where(std::uint64_t address) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT) return {};
    constexpr DWORD code = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(info.Protect & code)) return {};
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &module) || !module)
        return {};
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(module, path, MAX_PATH);
    std::wstring name(path, length);
    if (const auto slash = name.find_last_of(L"\\/"); slash != std::wstring::npos) name.erase(0, slash + 1);
    std::string narrow;  // module names are ASCII
    narrow.reserve(name.size());
    for (const wchar_t c : name) narrow.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return fmt::format("{}+0x{:X}", narrow, address - reinterpret_cast<std::uint64_t>(module));
}

// One log line: where the thread is, and the return addresses on its stack (at most 16).
void Report(const char* who, DWORD id) {
    const auto shot = Capture(id);
    if (!shot.ok) {
        logger::warn("Watchdog: {} (thread {}) could not be read", who, id);
        return;
    }
    std::string trace;
    std::size_t found = 0;
    for (std::size_t i = 0; i < shot.words && found < 16; ++i) {
        if (const auto place = Where(shot.stack[i]); !place.empty()) {
            trace += fmt::format("{}{}", found ? ", " : "", place);
            ++found;
        }
    }
    const auto at = Where(shot.rip);
    logger::warn("Watchdog: {} (thread {}) is at {}; return addresses on its stack: {}", who, id,
                 at.empty() ? fmt::format("0x{:X}", shot.rip) : at, trace.empty() ? "none found" : trace);
}

// Not while another program, lock screen, or UAC secure desktop is in front (the game may pause then).
bool GameInFront() noexcept {
    const HWND window = GetForegroundWindow();
    if (!window) {
#if defined(FPS_ENABLE_PRIVATE_BENCHMARK)
        return true;
#else
        return false;
#endif
    }
    if (IsIconic(window)) return false;
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process == GetCurrentProcessId();
}

// The heartbeat, on its own thread: one task at a time, which records when the main thread ran it. Posting may itself
// wait (F4SE's UI queue can be locked while it runs a long task), so the checks below never post.
DWORD WINAPI Post(void*) {
    const DWORD interval = std::clamp(limitMs / 4u, 250u, 1000u);
    for (;;) {
        if (WaitStop(interval)) break;
        if (pending.load(std::memory_order_acquire) || IsDebuggerPresent()) continue;
        postedAt.store(UnbiasedNowMs(), std::memory_order_relaxed);
        pending.store(true, std::memory_order_release);
        tasks->AddUITask([] {
            pending.store(false, std::memory_order_release);
        });
    }
    return 0;
}

DWORD WINAPI Watch(void*) {
    bool mainStalled = false, workerStalled = false, behindNoted = false;
    std::uint64_t mainReportedAt = 0, workerReportedAt = 0, stallStart = 0, lastBehindAt = 0;
    const DWORD interval = std::clamp(limitMs / 4u, 500u, 1000u);
    for (;;) {
        if (WaitStop(interval)) break;
        if (IsDebuggerPresent()) continue;
        const bool waiting = pending.load(std::memory_order_acquire);
        const auto posted = postedAt.load(std::memory_order_relaxed);
        const auto now = UnbiasedNowMs();
        const bool inFront = GameInFront();
        if (!inFront) lastBehindAt = now;
        // Rebase wait time across Alt-Tab / background pauses so returning to foreground never triggers an instant false stall.
        const auto effectiveStart = std::max(posted, lastBehindAt);
        const auto waited = (waiting && now >= effectiveStart) ? now - effectiveStart : 0;
        if (!waiting) {
            if (mainStalled) {
                mainStalled = false;
                const auto elapsed = now >= stallStart ? (now - stallStart) / 1000 : 0;
                logger::info("Watchdog: the main thread answers again after {} s", elapsed);
            }
        } else if (!inFront) {
            const auto rawWaited = now >= posted ? now - posted : 0;
            if (rawWaited >= limitMs && !behindNoted) {  // once a session: a stall seen while another program was in front is not reported
                behindNoted = true;
                logger::info("Watchdog: the main thread has not answered for {} s while another program is in front "
                             "(not reported; the game may pause in the background)", rawWaited / 1000);
            }
        } else if (waited < limitMs) {
            if (mainStalled) {
                mainStalled = false;
                const auto elapsed = now >= stallStart ? (now - stallStart) / 1000 : 0;
                logger::info("Watchdog: the main thread answers again after {} s", elapsed);
            }
        } else if (!mainStalled || now - mainReportedAt >= 30000) {
            if (!mainStalled) {
                stallStart = effectiveStart;
                logger::warn("Watchdog: the main thread has not answered for {} s (a long load or a menu can do this; "
                             "a frozen game does)", waited / 1000);
            }
            mainStalled = true;
            mainReportedAt = now;
            if (mainThread) Report("the main thread", mainThread);
            if (const auto frame = probe ? probe().frameThread : 0; frame && frame != mainThread) Report("the frame thread", frame);
        }
        // The worker: busy with one stage that long is never normal (its stages take milliseconds).
        const auto worker = probe ? probe() : WorkerState{};
        if (worker.thread && worker.busyMs >= limitMs) {
            if (!workerStalled || now - workerReportedAt >= 30000) {
                logger::warn("Watchdog: the sun cull worker has been busy with {} for {} s", worker.stage, worker.busyMs / 1000);
                workerStalled = true;
                workerReportedAt = now;
                Report("the sun cull worker", worker.thread);
            }
        } else if (workerStalled) {
            workerStalled = false;
            logger::info("Watchdog: the sun cull worker is idle again");
        }
    }
    return 0;
}
}  // namespace

// The process's first thread, the one Windows started the game on (its main loop). Not the thread that answers the
// heartbeat (UI tasks may run on a job thread) and not the one that loaded the plugin (a loader's thread, whose id a
// driver thread later reused in the lab, 2026-11-03): the earliest creation time among the process's threads.
DWORD InitialThread() noexcept {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    DWORD first = 0;
    ULONGLONG earliest = ~0ull;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId()) continue;
        const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
        if (!thread) continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetThreadTimes(thread, &created, &exited, &kernel, &user)) {
            const ULONGLONG at = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            if (at < earliest) {
                earliest = at;
                first = entry.th32ThreadID;
            }
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    return first;
}

void Start(std::uint32_t seconds, WorkerProbe worker) {
    static bool started = false;
    if (started || !seconds || stopping.load(std::memory_order_acquire)) return;
    tasks = F4SE::GetTaskInterface();
    if (!tasks) {
        logger::warn("Watchdog: no F4SE task interface; not started");
        return;
    }
    const HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) {
        logger::warn("Watchdog: stop event could not be created ({})", GetLastError());
        return;
    }
    stopEvent.store(ev, std::memory_order_release);
    started = true;
    limitMs = seconds * 1000;
    probe = worker;
    mainThread = InitialThread();
    using Describe = HRESULT (WINAPI*)(HANDLE, PCWSTR);
    const auto describe = reinterpret_cast<Describe>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"));
    // Create both threads suspended so a failed second CreateThread never leaves an orphaned heartbeat thread running.
    const HANDLE postThread = CreateThread(nullptr, 0, &Post, nullptr, CREATE_SUSPENDED, nullptr);
    const HANDLE watchThread = postThread ? CreateThread(nullptr, 0, &Watch, nullptr, CREATE_SUSPENDED, nullptr) : nullptr;
    if (!postThread || !watchThread) {
        logger::warn("Watchdog: its threads could not start ({})", GetLastError());
        stopping.store(true, std::memory_order_release);
        SetEvent(ev);
        if (postThread) {
            ResumeThread(postThread);
            CloseHandle(postThread);
        }
        if (watchThread) {
            ResumeThread(watchThread);
            CloseHandle(watchThread);
        }
        return;
    }
    if (describe) {
        describe(postThread, L"Faster Shadows watchdog heartbeat");
        describe(watchThread, L"Faster Shadows watchdog");
    }
    ResumeThread(postThread);
    ResumeThread(watchThread);
    CloseHandle(postThread);
    CloseHandle(watchThread);
    logger::info("Watchdog: reports where the main thread (thread {}) and the sun cull worker are if one stops for {} s",
                 mainThread, seconds);
}

void Stop() noexcept {
    stopping.store(true, std::memory_order_release);
    if (const HANDLE ev = stopEvent.load(std::memory_order_acquire)) SetEvent(ev);
}
}
