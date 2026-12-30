// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "CsLocalShadows.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>

using namespace fss::compat;

namespace {
int failures = 0;
void Check(bool ok, const char* what, int line) {
    if (!ok) {
        std::printf("FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) Check((x), #x, __LINE__)

struct TempDir {
    std::filesystem::path root;
    explicit TempDir(const char* name) : root(std::filesystem::temp_directory_path() / (std::string("fss_cs_test_") + name)) {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    void Write(const std::filesystem::path& rel, std::string_view content) const {
        const auto full = root / rel;
        std::error_code ec;
        std::filesystem::create_directories(full.parent_path(), ec);
        std::ofstream out(full, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
};
}  // namespace

int main() {
    {  // Empty / missing directory -> off
        TempDir dir("empty");
        const auto r = ResolveCsLocalShadows(dir.root, false);
        CHECK(!r.enabled);
    }

    {  // SettingsDefault.json enables it with no SettingsUser.json yet
        TempDir dir("default_only");
        dir.Write("SettingsDefault.json", R"({ "Light Limit Fix": { "EnableLocalShadows": true } })");
        const auto r = ResolveCsLocalShadows(dir.root, false);
        CHECK(r.enabled);
        CHECK(r.source == "SettingsDefault.json");
    }

    {  // SettingsDefault.json enables it, SettingsUser.json edits another section only -> still on
        TempDir dir("default_kept");
        dir.Write("SettingsDefault.json", R"({ "Light Limit Fix": { "EnableLocalShadows": true } })");
        dir.Write("SettingsUser.json", R"({ "Upscaling": { "frameGenerationMode": 0 } })");
        const auto r = ResolveCsLocalShadows(dir.root, false);
        CHECK(r.enabled);
        CHECK(r.source == "SettingsDefault.json");
    }

    {  // SettingsDefault.json enables it, SettingsUser.json explicitly turns it off -> off
        TempDir dir("user_disables_default");
        dir.Write("SettingsDefault.json", R"({ "Light Limit Fix": { "EnableLocalShadows": true } })");
        dir.Write("SettingsUser.json", R"({ "LightLimitFix": { "EnableLocalShadows": false } })");
        const auto r = ResolveCsLocalShadows(dir.root, false);
        CHECK(!r.enabled);
        CHECK(r.source == "SettingsUser.json");
    }

    {  // Integer 1/0 values and UTF-8 BOM
        TempDir dir("int_and_bom");
        dir.Write("SettingsUser.json", "\xEF\xBB\xBF{ \"LightLimitFix\": { \"EnableLocalShadows\": 1 } }");
        CHECK(ResolveCsLocalShadows(dir.root, true).enabled);
        dir.Write("SettingsUser.json", "\xEF\xBB\xBF{ \"LightLimitFix\": { \"EnableLocalShadows\": 0 } }");
        CHECK(!ResolveCsLocalShadows(dir.root, true).enabled);
    }

    {  // Unrelated nested key with same name does not fool scoped lookup
        TempDir dir("scoped_only");
        dir.Write("SettingsUser.json", R"({
            "OtherFeature": { "EnableLocalShadows": true, "Note": "\"EnableLocalShadows\": true" },
            "LightLimitFix": { "EnableLocalShadows": false }
        })");
        CHECK(!ResolveCsLocalShadows(dir.root, false).enabled);
    }

    {  // Empty LightLimitFix alongside populated Light Limit Fix does not clobber it
        TempDir dir("both_keys");
        dir.Write("SettingsUser.json", R"({
            "Light Limit Fix": { "EnableLocalShadows": true },
            "LightLimitFix": {}
        })");
        CHECK(ResolveCsLocalShadows(dir.root, false).enabled);
    }

    {  // Disable at Boot suppresses LightLimitFix even when EnableLocalShadows is true
        TempDir dir("disable_at_boot");
        dir.Write("SettingsUser.json", R"({
            "Disable at Boot": { "LightLimitFix": true },
            "LightLimitFix": { "EnableLocalShadows": true }
        })");
        const auto r = ResolveCsLocalShadows(dir.root, true);
        CHECK(!r.enabled);
        CHECK(r.source == "Disable at Boot");
    }

    {  // CS Overrides + _metadata.enabled + Overrides/User precedence (non-Bottled only)
        TempDir dir("overrides");
        dir.Write("Overrides/Lumina_LightLimitFix.json", R"({
            "EnableLocalShadows": true,
            "_metadata": { "modName": "Lumina", "enabled": true }
        })");
        CHECK(ResolveCsLocalShadows(dir.root, false).enabled);
        CHECK(!ResolveCsLocalShadows(dir.root, true).enabled);  // Bottled ignores legacy Overrides/

        // User override turns it back off
        dir.Write("Overrides/User/LightLimitFix.user.json", R"({ "EnableLocalShadows": false })");
        CHECK(!ResolveCsLocalShadows(dir.root, false).enabled);

        // Disabled metadata override is ignored
        TempDir dir2("overrides_disabled");
        dir2.Write("Overrides/Lumina_LightLimitFix.json", R"({
            "EnableLocalShadows": true,
            "_metadata": { "modName": "Lumina", "enabled": false }
        })");
        CHECK(!ResolveCsLocalShadows(dir2.root, false).enabled);
    }

    {  // Bottled / Open Shaders Baseline packs + Presets edits precedence
        TempDir dir("baseline");
        dir.Write("SettingsUser.json", R"({
            "Presets": {
                "baselinePackOrder": ["PackA", "../Escape"],
                "baseSettingsCustomizations": { "edits": {} }
            }
        })");
        dir.Write("Presets/PackA/Baseline/LightLimitFix.json", R"({ "EnableLocalShadows": true })");
        const auto r1 = ResolveCsLocalShadows(dir.root, true);
        CHECK(r1.enabled);
        CHECK(r1.source == "Presets/PackA/Baseline/LightLimitFix.json");

        // User delta edit in Presets overrides Baseline back to false
        dir.Write("SettingsUser.json", R"({
            "Presets": {
                "baselinePackOrder": ["PackA"],
                "baseSettingsCustomizations": {
                    "edits": { "Light Limit Fix": { "EnableLocalShadows": false } }
                }
            }
        })");
        CHECK(!ResolveCsLocalShadows(dir.root, true).enabled);
    }

    {  // Bottled _active.json fallback when SettingsUser.json has no Presets block
        TempDir dir("active_json");
        dir.Write("Presets/_active.json", R"({ "baselinePackIds": ["LuminaPack"] })");
        dir.Write("Presets/LuminaPack/Baseline/Lumina_LightLimitFix.json", R"({ "EnableLocalShadows": true })");
        CHECK(ResolveCsLocalShadows(dir.root, true).enabled);
    }

    {  // Malformed JSON never crashes and safely returns false
        TempDir dir("malformed");
        dir.Write("SettingsDefault.json", R"({ "Light Limit Fix": { "EnableLocalShadows": )");
        dir.Write("SettingsUser.json", R"([[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[)");
        CHECK(!ResolveCsLocalShadows(dir.root, false).enabled);
    }

    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("CsLocalShadowsTests: all passed\n");
    return EXIT_SUCCESS;
}
