// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Patch.h"

#include <Windows.h>

namespace fss::patch {
std::string ModuleOf(std::uintptr_t address) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &module) ||
        !module)
        return "no module";
    wchar_t path[MAX_PATH]{};
    const auto len = GetModuleFileNameW(module, path, MAX_PATH);
    if (!len) return "unknown module";
    const wchar_t* name = path;
    for (DWORD i = 0; i < len; ++i)
        if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    const int needed = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return "unknown module";
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, name, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

namespace {
std::string Hex(const std::uint8_t* bytes, std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) text += std::format("{}{:02X}", i ? " " : "", bytes[i]);
    return text;
}
std::uintptr_t JumpTarget(const std::uint8_t* code) {
    std::uintptr_t to = 0;
    if (code[0] == 0xE9 || code[0] == 0xE8) {
        std::int32_t rel = 0;
        std::memcpy(&rel, code + 1, 4);
        to = reinterpret_cast<std::uintptr_t>(code) + 5 + rel;
    } else if (code[0] == 0xFF && code[1] == 0x25) {
        std::int32_t rel = 0;
        std::memcpy(&rel, code + 2, 4);
        std::memcpy(&to, code + 6 + rel, sizeof(to));
    }
    return to;
}
// Where a foreign jump leads, through up to three trampolines (a hook library's gate outside any module, then its DLL).
std::string Destination(const std::uint8_t* code) {
    std::uintptr_t to = JumpTarget(code);
    if (!to) return "";
    std::string text = std::format(" (a jump to {} in {}", reinterpret_cast<const void*>(to), ModuleOf(to));
    for (int hop = 0; hop < 3 && ModuleOf(to) == "no module"; ++hop) {
        const auto next = JumpTarget(reinterpret_cast<const std::uint8_t*>(to));
        if (!next) break;
        to = next;
        text += std::format(", then to {} in {}", reinterpret_cast<const void*>(to), ModuleOf(to));
    }
    return text + ")";
}
}  // namespace

std::uintptr_t HookEntry(const char* name, std::uintptr_t target, std::span<const std::uint8_t> expected, std::size_t relocate, const void* thunk,
                         bool chain) {
    const auto* code = reinterpret_cast<const std::uint8_t*>(target);
    if (!target || relocate < 5 || relocate > expected.size()) return 0;
    if (std::memcmp(code, expected.data(), expected.size()) != 0) {
        const bool jump = code[0] == 0xE9 || (code[0] == 0xFF && code[1] == 0x25);
        const std::uintptr_t next = chain && jump ? JumpTarget(code) : 0;
        if (!next) {
            logger::warn("{}: the code at {} is not the expected game code (found {}){}; left alone", name, reinterpret_cast<const void*>(target),
                         Hex(code, expected.size()), Destination(code));
            return 0;
        }
        const auto dest = Destination(code);
        auto& trampoline = SKSE::GetTrampoline();
        auto* stub = static_cast<std::uint8_t*>(trampoline.allocate(14));
        const std::uint8_t indirect[6]{0xFF, 0x25, 0, 0, 0, 0};  // jmp [rip+0]
        std::memcpy(stub, indirect, sizeof(indirect));
        std::memcpy(stub + sizeof(indirect), &next, sizeof(next));
        FlushInstructionCache(GetCurrentProcess(), stub, 14);
        trampoline.write_branch<5>(target, reinterpret_cast<std::uintptr_t>(thunk));
        FlushInstructionCache(GetCurrentProcess(), code, 5);
        logger::info("{}: chained at {}{}", name, reinterpret_cast<const void*>(target), dest);
        return reinterpret_cast<std::uintptr_t>(stub);
    }
    auto& trampoline = SKSE::GetTrampoline();
    auto* stub = static_cast<std::uint8_t*>(trampoline.allocate(relocate + 14));
    std::memcpy(stub, code, relocate);
    const std::uint8_t jump[6]{0xFF, 0x25, 0, 0, 0, 0};  // jmp [rip+0]
    std::memcpy(stub + relocate, jump, sizeof(jump));
    const std::uintptr_t back = target + relocate;
    std::memcpy(stub + relocate + sizeof(jump), &back, sizeof(back));
    FlushInstructionCache(GetCurrentProcess(), stub, relocate + 14);
    trampoline.write_branch<5>(target, reinterpret_cast<std::uintptr_t>(thunk));
    if (relocate > 5) REL::safe_fill(target + 5, 0x90, relocate - 5);
    FlushInstructionCache(GetCurrentProcess(), code, relocate);
    logger::info("{}: hooked at {}", name, reinterpret_cast<const void*>(target));
    return reinterpret_cast<std::uintptr_t>(stub);
}

std::uintptr_t HookCall(const char* name, std::uintptr_t site, std::uintptr_t expected, const void* thunk) {
    const auto* code = reinterpret_cast<const std::uint8_t*>(site);
    if (!site || code[0] != 0xE8 || JumpTarget(code) != expected) {
        logger::warn("{}: the call at {} is not the expected game call (found {}){}; left alone", name, reinterpret_cast<const void*>(site),
                     site ? Hex(code, 5) : std::string("nothing"), site ? Destination(code) : std::string());
        return 0;
    }
    const auto original = SKSE::GetTrampoline().write_call<5>(site, reinterpret_cast<std::uintptr_t>(thunk));
    logger::info("{}: hooked the call at {}", name, reinterpret_cast<const void*>(site));
    return original;
}
}  // namespace fss::patch
