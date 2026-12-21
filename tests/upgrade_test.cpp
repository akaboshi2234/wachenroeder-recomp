// upgrade_test.cpp - unit tests for the versioned runtime/profile/save contract.
//
// Covers the launcher/runtime ABI exports, prepared-data metadata inspection
// (legacy v0.1 data vs current schema/ABI vs newer data) and the disc.json /
// complete marker rewrite used by automatic runtime upgrades. No game data,
// compiler or SDL3 required.
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "app/portable.hpp"
#include "i18n/json_mini.hpp"
#include "platform/fs.hpp"
#include "runtime/abi.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto lhs = (a);                                                              \
        const auto rhs = (b);                                                              \
        if (!(lhs == rhs)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);    \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

namespace fs = wach::fs;
using wach::u32;
using namespace wach::app::portable;

std::string scratch(const char* name) {
    const std::string dir = fs::utf8_from_path(std::filesystem::temp_directory_path() / name);
    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    std::filesystem::create_directories(fs::path_from_utf8(dir), ec);
    return dir;
}

void create_prepared_files(const std::string& dir) {
    std::string error;
    CHECK(fs::write_text_file(fs::resolve_path(dir, "complete"), "WachenroederRecomp portable runtime\nversion 0.1.0\n", &error));
    CHECK(fs::write_binary_file(fs::resolve_path(dir, "track1.iso"), std::vector<wach::u8>{1, 2, 3}, &error));
    CHECK(fs::write_binary_file(fs::resolve_path(dir, module_filename()), std::vector<wach::u8>{0}, &error));
}

void test_abi_exports() {
    CHECK_EQ(wach_abi_version(), wach::abi::kVersion);
    CHECK_EQ(wach_abi_min_module_version(), wach::abi::kMinModuleVersion);
    const u32 caps = wach_abi_capabilities();
    CHECK((caps & wach::abi::kCapBlockMetadata) != 0);
    CHECK((caps & wach::abi::kCapAbiVersioning) != 0);
    CHECK(wach::abi::kMinModuleVersion <= wach::abi::kVersion);
    CHECK(wach::abi::kVersion >= 2);  // versioned module exports exist from ABI 2
}

void test_inspect_runtime() {
    // Empty directory: nothing prepared, legacy defaults.
    {
        const std::string dir = scratch("wach_upgrade_empty");
        const RuntimeInfo info = inspect_runtime(dir);
        CHECK(!info.prepared);
        CHECK(!info.upgrade_needed);
        CHECK_EQ(info.schema_version, u32{1});
        CHECK_EQ(info.module_abi, u32{1});
        std::error_code ec;
        std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    }
    // Legacy v0.1 install: schema wach.portable/1 without ABI fields.
    {
        const std::string dir = scratch("wach_upgrade_legacy");
        create_prepared_files(dir);
        std::string error;
        CHECK(fs::write_text_file(fs::resolve_path(dir, "disc.json"),
                                  "{\n  \"schema\": \"wach.portable/1\",\n  \"version\": \"0.1.0\",\n"
                                  "  \"source\": \"/tmp/disc.cue\",\n  \"module\": \"libwachblocks.so\"\n}\n",
                                  &error));
        const RuntimeInfo info = inspect_runtime(dir);
        CHECK(info.prepared);
        CHECK(info.upgrade_needed);
        CHECK_EQ(info.schema_version, u32{1});
        CHECK_EQ(info.module_abi, u32{1});
        CHECK_EQ(info.runtime_abi, u32{1});
        CHECK_EQ(info.version, std::string("0.1.0"));
        std::error_code ec;
        std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    }
    // Current schema/ABI: no upgrade needed.
    {
        const std::string dir = scratch("wach_upgrade_current");
        create_prepared_files(dir);
        std::string error;
        const std::string disc =
            "{\n  \"schema\": \"wach.portable/2\",\n  \"version\": \"0.2.0\",\n  \"runtime_abi\": " +
            std::to_string(wach::abi::kVersion) + ",\n  \"module_abi\": " + std::to_string(wach::abi::kVersion) +
            "\n}\n";
        CHECK(fs::write_text_file(fs::resolve_path(dir, "disc.json"), disc, &error));
        const RuntimeInfo info = inspect_runtime(dir);
        CHECK(info.prepared);
        CHECK(!info.upgrade_needed);
        CHECK_EQ(info.schema_version, u32{2});
        CHECK_EQ(info.module_abi, wach::abi::kVersion);
        std::error_code ec;
        std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    }
    // Data from a newer launcher asks for a new launcher instead of upgrading.
    {
        const std::string dir = scratch("wach_upgrade_future");
        create_prepared_files(dir);
        std::string error;
        const std::string disc =
            "{\n  \"schema\": \"wach.portable/2\",\n  \"runtime_abi\": 99,\n  \"module_abi\": 99\n}\n";
        CHECK(fs::write_text_file(fs::resolve_path(dir, "disc.json"), disc, &error));
        const RuntimeInfo info = inspect_runtime(dir);
        CHECK(info.prepared);
        CHECK(info.upgrade_needed);
        CHECK_EQ(info.module_abi, u32{99});
        std::string upgrade_error;
        CHECK(!ensure_runtime_current(dir, &upgrade_error));
        CHECK(upgrade_error.find("newer than this launcher") != std::string::npos);
        std::error_code ec;
        std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    }
}

void test_update_metadata() {
    const std::string dir = scratch("wach_upgrade_metadata");
    create_prepared_files(dir);
    std::string error;
    const std::string legacy =
        "{\n"
        "  \"schema\": \"wach.portable/1\",\n"
        "  \"version\": \"0.1.0\",\n"
        "  \"source\": \"/tmp/disc.cue\",\n"
        "  \"product\": \"GS-9183\",\n"
        "  \"title\": \"WACHENRODER\",\n"
        "  \"blocks_lifted\": 5207,\n"
        "  \"launcher_art\": [\"title.ppm\", \"scene.ppm\"],\n"
        "  \"module\": \"libwachblocks.so\"\n"
        "}\n";
    CHECK(fs::write_text_file(fs::resolve_path(dir, "disc.json"), legacy, &error));
    CHECK(fs::write_text_file(fs::resolve_path(dir, "complete"),
                              "WachenroederRecomp portable runtime\nversion 0.1.0\nproduct GS-9183\n"
                              "source /tmp/disc.cue\nblocks 5207\nmodule libwachblocks.so\n",
                              &error));
    CHECK(update_prepared_abi_metadata(dir, wach::abi::kVersion, "0.2.0", &error));

    std::string disc_text;
    CHECK(fs::read_text_file(fs::resolve_path(dir, "disc.json"), disc_text, &error));
    wach::i18n::Json root;
    CHECK(wach::i18n::parse_json(disc_text, root, &error));
    CHECK(root.is_object());
    const auto get_string = [&](const char* key) {
        const wach::i18n::Json* value = root.find(key);
        return value != nullptr && value->is_string() ? value->as_string() : std::string();
    };
    const auto get_number = [&](const char* key) {
        const wach::i18n::Json* value = root.find(key);
        return value != nullptr && value->is_number() ? static_cast<u32>(value->as_number()) : 0u;
    };
    CHECK_EQ(get_string("schema"), std::string("wach.portable/2"));
    CHECK_EQ(get_string("version"), std::string("0.2.0"));
    CHECK_EQ(get_number("runtime_abi"), wach::abi::kVersion);
    CHECK_EQ(get_number("module_abi"), wach::abi::kVersion);
    CHECK_EQ(get_string("source"), std::string("/tmp/disc.cue"));
    CHECK_EQ(get_string("product"), std::string("GS-9183"));
    CHECK_EQ(get_string("title"), std::string("WACHENRODER"));
    CHECK_EQ(get_string("module"), std::string("libwachblocks.so"));
    CHECK_EQ(get_number("blocks_lifted"), u32{5207});
    const wach::i18n::Json* art = root.find("launcher_art");
    CHECK(art != nullptr && art->is_array() && art->items().size() == 2);

    std::string marker;
    CHECK(fs::read_text_file(fs::resolve_path(dir, "complete"), marker, &error));
    CHECK(marker.find("runtime_abi 2\n") != std::string::npos);
    CHECK(marker.find("product GS-9183\n") != std::string::npos);
    CHECK(marker.find("blocks 5207\n") != std::string::npos);
    CHECK_EQ(marker.find("runtime_abi 2\n"), marker.rfind("runtime_abi 2\n"));  // single line

    // Re-running the update is idempotent (no duplicate marker lines/fields).
    CHECK(update_prepared_abi_metadata(dir, wach::abi::kVersion, "0.2.0", &error));
    CHECK(fs::read_text_file(fs::resolve_path(dir, "complete"), marker, &error));
    CHECK_EQ(marker.find("runtime_abi 2\n"), marker.rfind("runtime_abi 2\n"));
    CHECK(fs::read_text_file(fs::resolve_path(dir, "disc.json"), disc_text, &error));
    CHECK(wach::i18n::parse_json(disc_text, root, &error));
    std::string path;
    CHECK(fs::read_text_file(fs::resolve_path(dir, "disc.json"), path, &error));
    CHECK_EQ(path.find("module_abi"), path.rfind("module_abi"));

    // Missing disc.json gets a minimal valid document.
    const std::string empty = scratch("wach_upgrade_nodiscjson");
    create_prepared_files(empty);
    CHECK(update_prepared_abi_metadata(empty, wach::abi::kVersion, "0.2.0", &error));
    CHECK(fs::read_text_file(fs::resolve_path(empty, "disc.json"), disc_text, &error));
    CHECK(wach::i18n::parse_json(disc_text, root, &error));
    CHECK(root.is_object());
    CHECK_EQ(get_string("schema"), std::string("wach.portable/2"));

    std::error_code ec;
    std::filesystem::remove_all(fs::path_from_utf8(dir), ec);
    std::filesystem::remove_all(fs::path_from_utf8(empty), ec);
}

}  // namespace

int main() {
    test_abi_exports();
    test_inspect_runtime();
    test_update_metadata();
    if (g_failures == 0) {
        std::printf("ALL RUNTIME UPGRADE TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d RUNTIME UPGRADE TEST FAILURE(S)\n", g_failures);
    return 1;
}
