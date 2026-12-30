// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::patch {
// The module that holds `address`, for log lines ("SkyrimSE.exe", "CommunityShaders.dll", ...).
std::string ModuleOf(std::uintptr_t address);
// Detours a function entry whose first bytes are `expected` (the first `relocate` of them are whole, position-independent
// instructions). With `chain`, an existing E9 or FF 25 jump at `target` is chained instead of refused. Returns the address
// that runs the original function, or 0 when the bytes differ, in which case nothing is written and the reason is logged.
std::uintptr_t HookEntry(const char* name, std::uintptr_t target, std::span<const std::uint8_t> expected, std::size_t relocate, const void* thunk,
                         bool chain = false);
// Hooks the call (E8 rel32) at `site`, which must call `expected`. Returns the original target, or 0 when the site holds
// something else (another mod's hook, another game build), in which case nothing is written and the reason is logged.
std::uintptr_t HookCall(const char* name, std::uintptr_t site, std::uintptr_t expected, const void* thunk);
}  // namespace fss::patch
