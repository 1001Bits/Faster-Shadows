// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "MenuSettings.h"
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
namespace fps::menu {
namespace {
const std::filesystem::path& IniPath() {
    static const std::filesystem::path p = [] {
        std::wstring exe(32768, L'\0');
        const auto len = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        const auto root = (len && len < exe.size()) ? std::filesystem::path(exe.substr(0, len)).parent_path() : std::filesystem::path(L".");
        return root / L"Data" / L"MCM" / L"Settings" / L"FasterShadows.ini";
    }();
    return p;
}
std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    return out;
}
std::string_view TrimAscii(std::string_view text) {
    while (!text.empty() && static_cast<unsigned char>(text.front()) <= ' ') text.remove_prefix(1);
    while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') text.remove_suffix(1);
    return text;
}
std::string NarrowAscii(const wchar_t* text) {
    std::string out;
    for (const auto* c = text; c && *c; ++c) out.push_back(static_cast<char>(*c < 0x80 ? *c : '?'));
    return out;
}
std::atomic<bool> changed{false};
std::atomic<bool> stopping{false};
std::atomic<HANDLE> stopEvent{nullptr};
std::filesystem::file_time_type WriteTime() noexcept {
    std::error_code ec;
    const auto when = std::filesystem::last_write_time(IniPath(), ec);
    return ec ? std::filesystem::file_time_type{} : when;
}
}
std::optional<bool> Saved(const wchar_t* section, const wchar_t* key) noexcept {
    try {
        const auto& path = IniPath();
        std::ifstream in(path, std::ios::binary);
        if (!in) return std::nullopt;
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (bytes.size() >= 2 && ((static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) ||
                                  (static_cast<unsigned char>(bytes[0]) == 0xFE && static_cast<unsigned char>(bytes[1]) == 0xFF))) {
            const auto value = static_cast<int>(GetPrivateProfileIntW(section, key, -1, path.c_str()));
            return value < 0 ? std::nullopt : std::optional<bool>{value != 0};
        }
        std::string_view body(bytes);
        if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
            static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF)
            body.remove_prefix(3);
        const auto wantSection = LowerAscii(NarrowAscii(section));
        const auto wantKey = LowerAscii(NarrowAscii(key));
        std::string currentSection;
        while (!body.empty()) {
            const auto nl = body.find('\n');
            auto line = TrimAscii(nl == std::string_view::npos ? body : body.substr(0, nl));
            body = nl == std::string_view::npos ? std::string_view{} : body.substr(nl + 1);
            if (line.empty() || line.front() == ';' || line.front() == '#') continue;
            if (line.front() == '[') {
                if (const auto close = line.find(']'); close != std::string_view::npos)
                    currentSection = LowerAscii(TrimAscii(line.substr(1, close - 1)));
                continue;
            }
            if (currentSection != wantSection) continue;
            const auto eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            if (LowerAscii(TrimAscii(line.substr(0, eq))) != wantKey) continue;
            auto val = TrimAscii(line.substr(eq + 1));
            if (val.empty()) return std::nullopt;
            char* end = nullptr;
            const std::string buf(val);
            const long parsed = std::strtol(buf.c_str(), &end, 10);
            if (end == buf.c_str()) return std::nullopt;
            return parsed != 0;
        }
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}
bool Watch(void (*everySecond)()) noexcept {
    try {
        if (!stopEvent.load(std::memory_order_acquire)) {
            const HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            HANDLE expected = nullptr;
            if (ev && !stopEvent.compare_exchange_strong(expected, ev, std::memory_order_acq_rel)) CloseHandle(ev);
        }
        std::thread([everySecond] {
            auto last = WriteTime();
            const HANDLE ev = stopEvent.load(std::memory_order_acquire);
            for (;;) {
                if (ev) {
                    if (WaitForSingleObject(ev, 1000) == WAIT_OBJECT_0) break;
                } else {
                    Sleep(1000);
                }
                if (stopping.load(std::memory_order_acquire)) break;
                if (everySecond) everySecond();
                const auto now = WriteTime();
                std::error_code ec;
                // A save in progress can leave the file empty for a moment: look again a second later.
                if (now == last || std::filesystem::file_size(IniPath(), ec) == 0 || ec) continue;
                last = now;
                changed.store(true, std::memory_order_release);
            }
        }).detach();
        return true;
    } catch (...) {
        return false;
    }
}
void Stop() noexcept {
    stopping.store(true, std::memory_order_release);
    if (const HANDLE ev = stopEvent.load(std::memory_order_acquire)) SetEvent(ev);
}
bool Changed() noexcept { return changed.exchange(false, std::memory_order_acq_rel); }
}
