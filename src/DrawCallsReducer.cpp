// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "DrawCallsReducer.h"
#include <cstring>
#include <fstream>
#include <utility>
namespace fps::dcr {
namespace {
// Resolve paths relative to the game executable directory (safe even when CWD != game folder).
const std::filesystem::path& GameRoot() {
    static const std::filesystem::path root = [] {
        std::wstring exe(32768, L'\0');
        const auto len = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!len || len >= exe.size()) return std::filesystem::path(L".");
        exe.resize(len);
        return std::filesystem::path(exe).parent_path();
    }();
    return root;
}
std::wstring GamePath(const wchar_t* rel) { return (GameRoot() / rel).wstring(); }
const std::wstring& PluginFile() { static const auto p = GamePath(L"Data\\F4SE\\Plugins\\DrawCallsReducer.dll"); return p; }
const std::wstring& MainIni() { static const auto p = GamePath(L"Data\\F4SE\\Plugins\\DrawCallsReducer.ini"); return p; }
const std::wstring& MenuIni() { static const auto p = GamePath(L"Data\\MCM\\Settings\\DrawCallsReducer.ini"); return p; }
const std::wstring& OwnIni() { static const auto p = GamePath(L"Data\\F4SE\\Plugins\\FasterShadows.ini"); return p; }
const std::wstring& OwnMenuIni() { static const auto p = GamePath(L"Data\\MCM\\Settings\\FasterShadows.ini"); return p; }
// The player's "No", so the question comes once (FasterShadows.ini stays the player's own; this file survives our updates).
const std::wstring& AnswersFile() { static const auto p = GamePath(L"Data\\F4SE\\Plugins\\FasterShadows-DrawCallsReducer.ini"); return p; }
constexpr wchar_t answersSection[] = L"DrawCallsReducer";
constexpr wchar_t answersKey[] = L"Declined";
// Set for the restart helper and so for the restarted game, which then never restarts again (no loop if a setting won't stay off).
constexpr wchar_t restartedVariable[] = L"FASTER_SHADOWS_DCR_RESTARTED";
constexpr wchar_t pluginModule[] = L"DrawCallsReducer.dll";

enum class Outcome { Unchecked, Absent, AlreadyOff, StandsDownItself, Declined, StillDeclined, TurnedOff, Restarting, RestartByHand,
                     WriteFailed, Failed };
Outcome outcome = Outcome::Unchecked;
bool checked = false;
bool labAnswer = false;  // the lab's FPS_BENCH_DCR_ANSWER answered (no question, no restart)
bool backedUp = false;
std::string changedFiles;
std::array<std::uint16_t, 4> version{};  // Draw Calls Reducer's file version, when read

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
std::string NarrowAscii(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (const wchar_t c : text) out.push_back(static_cast<char>(c < 0x80 ? c : '?'));
    return out;
}

bool Exists(const wchar_t* path) noexcept { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
// A DLL's file version from its version resource (VS_FIXEDFILEINFO), read as a data file: nothing of it runs.
std::optional<std::array<std::uint16_t, 4>> FileVersion(const wchar_t* path) noexcept {
    const auto module = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!module) return std::nullopt;
    std::optional<std::array<std::uint16_t, 4>> result;
    if (const auto found = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16))) {  // 16: RT_VERSION, whose macro is the ANSI form here
        const auto size = SizeofResource(module, found);
        const auto* bytes = static_cast<const std::uint8_t*>(LockResource(LoadResource(module, found)));
        // VS_VERSIONINFO: its fixed part starts at the first 32-bit aligned VS_FFI_SIGNATURE.
        for (DWORD at = 0; bytes && at+sizeof(VS_FIXEDFILEINFO) <= size; at += 4) {
            VS_FIXEDFILEINFO info{};
            std::memcpy(&info, bytes+at, sizeof(info));
            if (info.dwSignature != VS_FFI_SIGNATURE) continue;
            result = std::array<std::uint16_t, 4>{HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS), HIWORD(info.dwFileVersionLS),
                                                  LOWORD(info.dwFileVersionLS)};
            break;
        }
    }
    FreeLibrary(module);
    return result;
}
std::optional<int> Read(const wchar_t* file, std::wstring_view key, std::wstring_view from = section) {
    if (!Exists(file)) return std::nullopt;
    std::ifstream in(std::filesystem::path(file), std::ios::binary);
    if (!in) return std::nullopt;
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() >= 2 && ((static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) ||
                              (static_cast<unsigned char>(bytes[0]) == 0xFE && static_cast<unsigned char>(bytes[1]) == 0xFF))) {
        const std::wstring sectionName(from), keyName(key);
        wchar_t text[32]{};
        GetPrivateProfileStringW(sectionName.c_str(), keyName.c_str(), L"?", text, 32, file);
        if (text[0] == L'?' && !text[1]) return std::nullopt;
        return static_cast<int>(GetPrivateProfileIntW(sectionName.c_str(), keyName.c_str(), 0, file));
    }
    std::string_view body(bytes);
    if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF)
        body.remove_prefix(3);
    const auto wantSection = LowerAscii(NarrowAscii(from));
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
        if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') || (val.front() == '\'' && val.back() == '\'')))
            val = val.substr(1, val.size() - 2);
        const std::string buf(val);
        return static_cast<int>(std::strtol(buf.c_str(), nullptr, 10));
    }
    return std::nullopt;
}
State ReadState() {
    State state;
    const auto read = [](std::wstring_view key) {
        return Switch{Read(MainIni().c_str(), key), Read(MenuIni().c_str(), key), Read(MenuIni().c_str(), key, syncSection)};
    };
    state.enable = read(enableKey);
    for (std::size_t i = 0; i < sunKeys.size(); ++i) state.sun[i] = read(sunKeys[i]);
    return state;
}
std::wstring FingerprintNow(const State& state) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    std::uint64_t size = 0, written = 0;
    if (GetFileAttributesExW(PluginFile().c_str(), GetFileExInfoStandard, &data)) {
        size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        written = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    }
    return Fingerprint(size, written, state);
}
bool DeclinedBefore(const std::wstring& fingerprint) {
    wchar_t text[256]{};
    GetPrivateProfileStringW(answersSection, answersKey, L"", text, 256, AnswersFile().c_str());
    return fingerprint == text;
}
void RememberNo(const std::wstring& fingerprint) {
    const auto& answers = AnswersFile();
    if (!Exists(answers.c_str())) {
        std::ofstream file(std::filesystem::path(answers), std::ios::binary);
        file << "; Faster Shadows: your answer to its startup question about Draw Calls Reducer's sun shadow features. It asks again\r\n"
                "; when Draw Calls Reducer or those settings change, or when this file is deleted.\r\n";
    }
    WritePrivateProfileStringW(answersSection, answersKey, fingerprint.c_str(), answers.c_str());
}
// Draw Calls Reducer's three sun shadow switches to 0: in its INI (a copy kept once as .FasterShadows.bak), and, when it has made
// MCM's saved settings, there in [Features] and in its sync baseline, so its menu shows them off and no menu edit is pending.
// The settings file gets only keys it already has (Draw Calls Reducer lays it out itself on its first start). True when all
// three read back off.
bool TurnOff() {
    backedUp = false;
    const auto backup = [](const wchar_t* file) {
        if (CopyFileW(file, (std::wstring(file) + L".FasterShadows.bak").c_str(), TRUE)) backedUp = true;
    };
    const auto write = [](const wchar_t* file, std::wstring_view from, std::wstring_view key) {
        return WritePrivateProfileStringW(std::wstring(from).c_str(), std::wstring(key).c_str(), L"0", file) != 0;
    };
    bool ok = true;
    const auto& mainIni = MainIni();
    const auto& menuIni = MenuIni();
    if (Exists(mainIni.c_str())) backup(mainIni.c_str());
    for (const auto key : sunKeys) ok = write(mainIni.c_str(), section, key) && ok;
    changedFiles = "Data/F4SE/Plugins/DrawCallsReducer.ini";
    if (Exists(menuIni.c_str())) {
        backup(menuIni.c_str());
        for (const auto from : {section, syncSection})
            for (const auto key : sunKeys)
                if (Read(menuIni.c_str(), key, from)) ok = write(menuIni.c_str(), from, key) && ok;
        changedFiles += " and Data/MCM/Settings/DrawCallsReducer.ini";
    }
    const auto state = ReadState();
    return ok && std::none_of(state.sun.begin(), state.sun.end(), [](const Switch& value) { return On(value); });
}
// Lab launches can't answer a message box: FPS_BENCH_DCR_ANSWER=yes|no (tools/benchmark/run.py, private DLL) answers instead,
// every launch (no remembered answer), and never restarts the game.
std::optional<bool> LabAnswer() {
#if defined(FPS_ENABLE_PRIVATE_BENCHMARK)
    if (wchar_t lab[8]{}; GetEnvironmentVariableW(L"FPS_BENCH_DCR_ANSWER", lab, 8) - 1 < 7) {
        labAnswer = true;
        return lab[0] == L'y' || lab[0] == L'Y';
    }
#endif
    return std::nullopt;
}
bool Ask(const std::wstring& text) {
    return MessageBoxW(nullptr, text.c_str(), std::wstring(title).c_str(),
                       MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON1 | MB_TOPMOST | MB_SETFOREGROUND) == IDYES;
}
void Tell(std::wstring_view text, UINT icon) {
    if (labAnswer) return;
    MessageBoxW(nullptr, std::wstring(text).c_str(), std::wstring(title).c_str(), MB_OK | icon | MB_TOPMOST | MB_SETFOREGROUND);
}
// Start the restart helper (RestartScript, hidden PowerShell). False when it can't be started or a restart already happened.
bool StartRestart() {
    if (labAnswer || GetEnvironmentVariableW(restartedVariable, nullptr, 0) > 0) return false;
    std::wstring exe(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (!length || length >= exe.size()) return false;
    exe.resize(length);
    const auto folder = std::filesystem::path(exe).parent_path();
    const auto loader = folder / L"f4se_loader.exe";
    wchar_t system[MAX_PATH]{};
    const auto systemLength = GetSystemDirectoryW(system, MAX_PATH);
    if (!systemLength || systemLength >= MAX_PATH) return false;
    const auto shell = std::filesystem::path(system) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
    std::error_code ec;
    if (!std::filesystem::exists(loader, ec) || !std::filesystem::exists(shell, ec)) return false;
    std::wstring command = L"\"" + shell.wstring() + L"\" -NoLogo -NoProfile -NonInteractive -WindowStyle Hidden -Command \"" +
                           RestartScript(GetCurrentProcessId(), loader.wstring(), folder.wstring()) + L"\"";
    SetEnvironmentVariableW(restartedVariable, L"1");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    // Out of the game's job if it has one (a launcher that ends the job's processes with the game would end the helper too).
    bool started = CreateProcessW(shell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB,
                                  nullptr, folder.c_str(), &startup, &process) != 0;
    if (!started)
        started = CreateProcessW(shell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, folder.c_str(),
                                 &startup, &process) != 0;
    if (!started) {
        SetEnvironmentVariableW(restartedVariable, nullptr);
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}
void Check(bool early) noexcept {
    if (std::exchange(checked, true)) return;
    try {
        // Faster Shadows turned off in its INI/MCM, or with all of its own sun shadow features disabled, has nothing to ask for.
        const auto ownFlag = [](std::wstring_view sec, std::wstring_view iniKey, std::wstring_view mcmKey, bool fallback) {
            if (const auto mcm = Read(OwnMenuIni().c_str(), mcmKey, sec)) return *mcm != 0;
            if (const auto ini = Read(OwnIni().c_str(), iniKey, sec)) return *ini != 0;
            return fallback;
        };
        const bool ownEnabled = ownFlag(L"General", L"Enabled", L"bEnabled", true);
        const bool ownSunActive = ownFlag(L"SunShadows", L"CascadeCadence", L"bCascadeCadence", true) ||
                                  ownFlag(L"SunShadows", L"CullOnWorkerThread", L"bCullOnWorkerThread", true) ||
                                  ownFlag(L"SunShadows", L"Enabled", L"bEnabled", false);
        const HMODULE loadedMod = GetModuleHandleW(pluginModule);
        if (!ownEnabled || !ownSunActive || (!Exists(PluginFile().c_str()) && !loadedMod)) {
            outcome = Outcome::Absent;
            return;
        }
        const auto state = ReadState();
        if (!NeedsAsking(state)) {
            outcome = Outcome::AlreadyOff;
            return;
        }
        std::wstring dllPath = PluginFile();
        if (!Exists(dllPath.c_str()) && loadedMod) {
            std::wstring modPath(32768, L'\0');
            if (const auto len = GetModuleFileNameW(loadedMod, modPath.data(), static_cast<DWORD>(modPath.size())); len && len < modPath.size()) {
                modPath.resize(len);
                dllPath = std::move(modPath);
            }
        }
        if (const auto read = FileVersion(dllPath.c_str()); read && dcr::StandsDownItself(*read)) {
            version = *read;
            outcome = Outcome::StandsDownItself;
            return;
        }
        const auto fingerprint = FingerprintNow(state);
        const auto lab = LabAnswer();
        if (!lab && DeclinedBefore(fingerprint)) {
            outcome = Outcome::StillDeclined;
            return;
        }
        // Loaded already means read already: F4SE 0.6 calls each plugin's Load right after loading it, and Draw Calls Reducer
        // reads its settings in its Load. A preload comes before any plugin's Load (it has no preload of its own).
        const bool alreadyRead = !early && GetModuleHandleW(pluginModule);
        std::wstring text(question);
        if (alreadyRead) text += restartLine;
        if (!(lab ? *lab : Ask(text))) {
            if (!lab) RememberNo(fingerprint);
            outcome = Outcome::Declined;
            return;
        }
        if (!TurnOff()) {
            outcome = Outcome::WriteFailed;
            Tell(writeFailed, MB_ICONWARNING);
            return;
        }
        if (!alreadyRead) {
            outcome = Outcome::TurnedOff;
            return;
        }
        outcome = StartRestart() ? Outcome::Restarting : Outcome::RestartByHand;
        if (outcome == Outcome::RestartByHand) Tell(restartByHand, MB_ICONINFORMATION);
    } catch (...) {
        outcome = Outcome::Failed;
    }
}
void Report() {
    switch (outcome) {
    case Outcome::AlreadyOff:
        logger::info("Draw Calls Reducer is installed with its sun shadow features off; both run side by side");
        break;
    case Outcome::StandsDownItself:
        logger::info("Draw Calls Reducer {}.{}.{}.{} turns its sun shadow features off by itself beside Faster Shadows; no question asked, "
                     "both run side by side", version[0], version[1], version[2], version[3]);
        break;
    case Outcome::Declined:
    case Outcome::StillDeclined:
        logger::info("Draw Calls Reducer's sun shadow features stay on ({}No at the startup question; it comes again when they or Draw "
                     "Calls Reducer change, or after deleting Data/F4SE/Plugins/FasterShadows-DrawCallsReducer.ini): Faster Shadows "
                     "stands down where it finds their hooks", outcome == Outcome::Declined ? "" : "answered before: ");
        break;
    case Outcome::TurnedOff:
        logger::info("Draw Calls Reducer's sun shadow features turned off as asked at startup, in {}{}; its other features keep working",
                     changedFiles, backedUp ? " (the old file kept as .FasterShadows.bak)" : "");
        break;
    case Outcome::Restarting:
        logger::info("Draw Calls Reducer's sun shadow features turned off as asked at startup, in {}{}; it had already read its settings, so the game restarts now",
                     changedFiles, backedUp ? " (the old file kept as .FasterShadows.bak)" : "");
        break;
    case Outcome::RestartByHand:
        logger::info("Draw Calls Reducer's sun shadow features turned off as asked at startup, in {}; it had already read its settings, "
                     "so they take effect at the next start{}", changedFiles, labAnswer ? " (lab answer: no restart)" : "");
        break;
    case Outcome::WriteFailed:
        logger::warn("Draw Calls Reducer's sun shadow features could not be turned off ({} not written or read back on); they stay on",
                     changedFiles);
        break;
    case Outcome::Failed:
        logger::warn("Draw Calls Reducer check failed; nothing was changed");
        break;
    default:
        break;
    }
}
}
bool Loaded() noexcept { return GetModuleHandleW(pluginModule) != nullptr; }
void CheckEarly() noexcept { Check(true); }
void CheckAtLoad() noexcept {
    Check(false);
    try {
        Report();
    } catch (...) {
    }
    if (outcome == Outcome::Restarting) {
        if (const auto log = spdlog::default_logger()) log->flush();
        // Still inside F4SE's plugin loading: no window, nothing to save. The helper starts the game again once this one has ended.
        TerminateProcess(GetCurrentProcess(), 0);
    }
}
}
