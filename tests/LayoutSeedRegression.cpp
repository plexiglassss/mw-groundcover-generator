// SPDX-License-Identifier: MIT
#include "gui/LayoutSeed.h"

#include <chrono>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>

namespace fs = std::filesystem;
namespace {
int checks = 0;
void require(bool condition, const char* message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}
boost::property_tree::ptree roundTrip(const boost::property_tree::ptree& settings) {
    std::stringstream text;
    boost::property_tree::ini_parser::write_ini(text, settings);
    boost::property_tree::ptree result;
    boost::property_tree::ini_parser::read_ini(text, result);
    return result;
}
boost::property_tree::ptree readSettings(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    boost::property_tree::ptree result;
    boost::property_tree::ini_parser::read_ini(stream, result);
    return result;
}
std::string readBytes(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
struct Cleanup {
    fs::path path;
    ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
};
}

int main() {
    try {
        boost::property_tree::ptree settings;
        auto state = LayoutSeedState::fromSettings(settings);
        require(state.keepLayout && !state.lastSeed, "first launch defaults to keeping layout without inventing a stored seed");
        require(state.chooseSeed(123456u) == 123456u, "first run uses supplied clock seed");
        require(state.chooseSeed(987654u) == 123456u, "repeat retains layout despite later clock");
        state.updateSettings(settings);
        auto restarted = LayoutSeedState::fromSettings(roundTrip(settings));
        require(restarted.keepLayout && restarted.lastSeed == 123456u, "pre-launch persistence survives restart or stopped operation");
        require(restarted.chooseSeed(999999u) == 123456u, "restart retains saved layout");

        restarted.keepLayout = false;
        require(restarted.chooseSeed(123456u) == 123457u, "unchecked same-second generation requests a different seed");
        require(restarted.chooseSeed(456789u) == 456789u, "unchecked generation uses new clock seed");
        restarted.updateSettings(settings);
        auto newLayouts = LayoutSeedState::fromSettings(roundTrip(settings));
        require(!newLayouts.keepLayout && newLayouts.lastSeed == 456789u, "unchecked preference and latest seed both survive restart");
        require(newLayouts.chooseSeed(456789u) == 456790u, "unchecked restart avoids immediately repeating its last seed");
        newLayouts.keepLayout = true;
        require(newLayouts.chooseSeed(765432u) == 456790u, "re-enabling keep layout keeps the most recently chosen layout");

        const auto maximum = std::numeric_limits<unsigned>::max();
        require(LayoutSeedState::parseSeed("0") == 0u, "zero seed is valid rather than missing");
        require(LayoutSeedState::parseSeed(std::to_string(maximum)) == maximum, "maximum unsigned seed is valid");
        require(LayoutSeedState::parseSeed("00042") == 42u, "decimal leading zeroes remain decimal");
        for (const auto& invalid : {std::string(), std::string("-1"), std::string("+1"),
                std::string("12oops"), std::string(" 12"), std::string("12 "), std::string("0x10"),
                std::string("1.0"), std::to_string(maximum) + "0"}) {
            require(!LayoutSeedState::parseSeed(invalid), "invalid or overflowing seed must not be partially accepted");
            boost::property_tree::ptree bad;
            bad.put(LayoutSeedState::LAST_SEED_KEY, invalid);
            auto recovered = LayoutSeedState::fromSettings(bad);
            require(!recovered.lastSeed && recovered.chooseSeed(80u) == 80u,
                "invalid stored seed starts a new valid layout without failing generation");
        }
        LayoutSeedState boundary;
        require(boundary.chooseSeed(0u) == 0u && boundary.chooseSeed(8u) == 0u, "initial zero seed remains reusable");
        boundary.keepLayout = false;
        require(boundary.chooseSeed(maximum) == maximum, "new layout accepts maximum seed");
        require(boundary.chooseSeed(maximum) == 0u, "same-tick maximum seed advances with defined unsigned wraparound");
        boundary.updateSettings(settings);
        require(LayoutSeedState::fromSettings(roundTrip(settings)).lastSeed == 0u, "zero boundary survives settings serialization");

        boost::property_tree::ptree preserved;
        preserved.put("Generate.Configuration", "custom-generator.ini");
        preserved.put("Generate.Output", "custom-grass.esp");
        preserved.put("Regenerate.Configuration", "custom-regenerate.ini");
        preserved.put("General.MorrowindDirectory", "unchanged-game-path");
        preserved.put("FutureFeature.ExistingOption", "keep-me");
        preserved.put(LayoutSeedState::KEEP_LAYOUT_KEY, "malformed");
        require(LayoutSeedState::fromSettings(preserved).keepLayout, "malformed preference keeps safe default enabled");
        preserved.put(LayoutSeedState::KEEP_LAYOUT_KEY, "false");
        require(!LayoutSeedState::fromSettings(preserved).keepLayout, "spelled-out false preference is accepted");
        state.updateSettings(preserved);
        const auto decoded = roundTrip(preserved);
        require(decoded.get<std::string>("Generate.Configuration") == "custom-generator.ini"
            && decoded.get<std::string>("Generate.Output") == "custom-grass.esp"
            && decoded.get<std::string>("Regenerate.Configuration") == "custom-regenerate.ini"
            && decoded.get<std::string>("General.MorrowindDirectory") == "unchanged-game-path"
            && decoded.get<std::string>("FutureFeature.ExistingOption") == "keep-me",
            "seed serialization preserves every existing known and unknown settings field");
        LayoutSeedState empty;
        empty.updateSettings(preserved);
        require(!preserved.get_optional<std::string>(LayoutSeedState::LAST_SEED_KEY), "missing seed is omitted rather than serialized as zero");
        require(preserved.get<std::string>("General.MorrowindDirectory") == "unchanged-game-path", "removing missing seed preserves neighboring settings");

        const auto root = fs::temp_directory_path() / ("mwgc-layout-seed-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Cleanup cleanup{root};
        fs::create_directory(root);
        const auto file = root / fs::path(u8"settings-\u00e9.ini");
        state.updateSettings(preserved);
        saveGuiSettings(file, preserved);
        auto disk = readSettings(file);
        require(LayoutSeedState::fromSettings(disk).lastSeed == 123456u, "atomic settings save persists a reusable seed at a Unicode path");
        require(disk.get<std::string>("FutureFeature.ExistingOption") == "keep-me", "atomic settings save preserves unrelated settings");
        state.keepLayout = false;
        state.chooseSeed(maximum);
        state.updateSettings(preserved);
        saveGuiSettings(file, preserved);
        disk = readSettings(file);
        const auto replaced = LayoutSeedState::fromSettings(disk);
        require(!replaced.keepLayout && replaced.lastSeed == maximum, "atomic settings save replaces existing file with complete new state");

        const auto previousBytes = readBytes(file);
        auto invalidTree = preserved;
        invalidTree.add(LayoutSeedState::LAST_SEED_KEY, "duplicate-key");
        bool rejected = false;
        try { saveGuiSettings(file, invalidTree); }
        catch (const std::exception&) { rejected = true; }
        require(rejected && readBytes(file) == previousBytes, "failed settings serialization leaves previous settings file intact");
        require(std::distance(fs::directory_iterator(root), fs::directory_iterator()) == 1,
            "failed settings save removes its temporary directory");
        rejected = false;
        try { saveGuiSettings(root / "missing-parent" / "settings.ini", preserved); }
        catch (const std::exception&) { rejected = true; }
        require(rejected && state.lastSeed == maximum, "unwritable settings location does not discard in-memory seed");
        state.keepLayout = true;
        require(state.chooseSeed(999u) == maximum, "generation can reuse in-memory seed after persistence failure");

        std::cout << "PASS: " << checks << " layout seed and settings checks\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
