#pragma once

#include <charconv>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <boost/property_tree/ini_parser.hpp>

#include "logic/WriteControl.h"

// GUI-only layout preference. Choosing a seed never changes the generator's
// random-number algorithm, and the caller passes the resulting value by copy.
struct LayoutSeedState {
    static constexpr const char* KEEP_LAYOUT_KEY = "General.KeepLayoutForFasterRepeats";
    static constexpr const char* LAST_SEED_KEY = "General.LastLayoutSeed";

    bool keepLayout = true;
    std::optional<unsigned> lastSeed;

    static std::optional<unsigned> parseSeed(std::string_view text) {
        if (text.empty()) return std::nullopt;
        unsigned seed = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), seed);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) return std::nullopt;
        return seed;
    }

    static LayoutSeedState fromSettings(const boost::property_tree::ptree& settings) {
        LayoutSeedState state;
        // Missing or malformed preference keeps the default enabled. Files
        // written by this application use 0/1; accept spelled-out booleans too.
        const auto keep = settings.get_optional<std::string>(KEEP_LAYOUT_KEY);
        if (keep && (*keep == "0" || *keep == "false")) state.keepLayout = false;
        const auto seed = settings.get_optional<std::string>(LAST_SEED_KEY);
        if (seed) state.lastSeed = parseSeed(*seed);
        return state;
    }

    unsigned chooseSeed(unsigned currentTimeSeed) {
        if (keepLayout && lastSeed) return *lastSeed;
        auto chosen = currentTimeSeed;
        // A second click within the same clock tick must still request a new
        // layout. Unsigned wraparound is intentional and includes seed zero.
        if (lastSeed && chosen == *lastSeed) ++chosen;
        lastSeed = chosen;
        return chosen;
    }

    void updateSettings(boost::property_tree::ptree& settings) const {
        settings.put(KEEP_LAYOUT_KEY, keepLayout ? "1" : "0");
        if (lastSeed) settings.put(LAST_SEED_KEY, std::to_string(*lastSeed));
        else if (auto general = settings.get_child_optional("General")) general->erase("LastLayoutSeed");
    }
};

// Publish the complete existing settings tree together with the chosen seed.
// On the UI thread there is no active WriteControlScope, so this cannot change
// a running worker's cancellation state. Failure leaves its old file intact.
inline void saveGuiSettings(const std::filesystem::path& path,
                            const boost::property_tree::ptree& settings) {
    saveTransactionally(path, [&](const std::filesystem::path& temporary) {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) throw std::runtime_error("Could not open temporary settings file");
        boost::property_tree::ini_parser::write_ini(stream, settings);
        stream.flush();
        if (!stream) throw std::runtime_error("Could not flush temporary settings file");
        stream.close();
        if (!stream) throw std::runtime_error("Could not close temporary settings file");
    });
}
