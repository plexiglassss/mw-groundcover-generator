#include "logic/Configuration.h"
#include "esp/ESFileContainer.h"
#include "logic/Lawnmower.h"
#include <iostream>
#include <stdexcept>
#include <cmath>
#include <vector>
int main(int argc, char** argv) {
    try {
        int checks = 0;
        auto require = [&](bool value, const char* msg) { if (!value) throw std::runtime_error(msg); ++checks; };
        using A = ArchitectureClearance;
        require(canUseGenericExplicitClearance("ex_generic_01", "x/generic.nif"), "legacy generic static can use explicit collision");
        require(!canUseGenericExplicitClearance("nograss_small", "x/generic.nif"), "no-grass marker cannot use generic geometry");
        require(!canUseGenericExplicitClearance("ex_generic_01", "x/nograss.nif"), "no-grass model cannot use generic geometry");
        require(!canUseGenericExplicitClearance("ex_bridge_01", "x/generic.nif"), "skip list remains protected");
        require(isLawnmowerSmallFloraRefId("flora_herb_01"), "herb gets compact clearance");
        require(isLawnmowerSmallFloraRefId("flora_flower_01"), "flower gets compact clearance");
        require(!isLawnmowerSmallFloraRefId("flora_flower_planter"), "planter remains protected");
        require(!isLawnmowerSmallFloraRefId("flora_reed_fence"), "fence remains protected");
        require(isExplicitNoGrassRefId("NOGRASS_LARGE"), "no-grass classification case insensitive");
        if (argc >= 2) {
            std::vector<spdlog::sink_ptr> sinks;
            auto logger = std::make_shared<spdlog::logger>("coverage-config-test", sinks.begin(), sinks.end());
            auto cfg = loadConfigurationFromIni(logger, argv[1]);
            auto dense = cfg.get(Selector("AI_Grass"));
            require(dense && dense->get().placeMeshesBehaviour, "AI_Grass profile exists");
            const auto& b = *dense->get().placeMeshesBehaviour;
            require(b.gap == 40, "dense grass gap");
            require(b.placements.front().positionRandomization.min == -10 && b.placements.front().positionRandomization.max == 10, "base jitter");
            require(b.sparseTileChance == 1, "dense tiles not skipped");
            require(b.patches.size() == 4 && b.patches.front().gap == 50, "preserved AI patch spacing");
            auto road = cfg.get(Selector("AI_Dirtroad"));
            require(road && road->get().placeMeshesBehaviour, "road profile exists");
            require(std::abs(road->get().placeMeshesBehaviour->sparseTileChance - (1.f-512.f/630.f)) < 0.00001f, "preserved legacy sparse road rate");
            auto reg = cfg.get(Selector("RM_rock_01", "Ascadian Isles Region"));
            require(reg && reg->get().placeMeshesBehaviour && reg->get().placeMeshesBehaviour->gap == 180, "region override");
            require(cfg.get(Selector("RM_rock_01"))->get().placeMeshesBehaviour->gap == 280, "other regions unchanged");
            require(cfg.lawnmowerLegacyObjectPatchPadding && *cfg.lawnmowerLegacyObjectPatchPadding == 32, "legacy object extra padding");
            require(cfg.lawnmowerStaticFootprint && cfg.lawnmowerStaticFootprintPadding == 12, "new static footprint INI settings");
        }
        std::cout << "Coverage config and classifier regression: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
