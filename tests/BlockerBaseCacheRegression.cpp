// SPDX-License-Identifier: MIT
#include "logic/BlockerBaseCache.h"

#include <bit>
#include <chrono>
#include <iostream>
#include <map>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {
unsigned checks = 0;
void require(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
Configuration configuration(bool organic = false, bool footprint = true, bool architecture = true,
                            float treeRadius = 24.0f) {
    return Configuration({}, 0, "test", true, true, true, 30.0f, organic,
                         treeRadius, 11.0f, 9.0f, 4.0f, true, true, 10.0f, 14.0f,
                         {}, architecture, 0.0f, 7.0f, footprint, 12.0f);
}
std::shared_ptr<const SolidModel> model(bool explicitCollision, bool visual, bool footprint) {
    auto result = std::make_shared<SolidModel>();
    result->hasExplicitCollision = explicitCollision;
    result->usesVisualFallback = visual;
    result->includesVisualSurface = footprint;
    result->collisionBounds = {{-1,-1,0},{1,1,1},true};
    result->collisionTriangles.push_back({{-1,-1,0},{1,-1,0},{0,1,1}});
    return result;
}
struct Context {
    std::map<std::string,std::string> statics, doors;
    std::map<std::string,ContainerMetadata> containers;
    std::map<std::tuple<std::string,bool,bool>,std::shared_ptr<const SolidModel>> models;
    std::vector<std::tuple<std::string,bool,bool>> modelRequests;
    std::size_t staticQueries = 0, doorQueries = 0, containerQueries = 0;
    BlockerBaseProperties resolve(const Configuration& cfg, const std::string& id, bool solid = true) {
        return resolveBlockerBase(cfg, solid, id,
            [&](const std::string& key) -> const std::string* {
                ++staticQueries; const auto found = statics.find(normalizeContainerId(key));
                return found == statics.end() ? nullptr : &found->second;
            }, [&](const std::string& key) -> const std::string* {
                ++doorQueries; const auto found = doors.find(normalizeContainerId(key));
                return found == doors.end() ? nullptr : &found->second;
            }, [&](const std::string& key) -> const ContainerMetadata* {
                ++containerQueries; const auto found = containers.find(normalizeContainerId(key));
                return found == containers.end() ? nullptr : &found->second;
            }, [&](const std::string& path, bool visual, bool footprint) -> std::shared_ptr<const SolidModel> {
                const auto request = std::tuple(path,visual,footprint);
                modelRequests.push_back(request); const auto found = models.find(request);
                return found == models.end() ? nullptr : found->second;
            });
    }
};
using D = BlockerBaseProperties::Disposition;

void boundedExactKeys() {
    unsigned calls = 0;
    const auto resolve = [&](const std::string& id) { ++calls; BlockerBaseProperties result; result.radius = static_cast<float>(id.size()); return result; };
    BlockerBaseCache cache;
    require(cache.get("tree",resolve).radius == 4, "initial key lookup");
    require(cache.get("tree",resolve).radius == 4 && calls == 1, "identical key reused");
    cache.get("TREE",resolve);
    const std::string nul("tree\0house",10);
    require(cache.get(nul,resolve).radius == 10 && calls == 3, "case and embedded bytes retain independent cache keys");
    require(cache.get(nul,resolve).radius == 10 && calls == 3, "embedded-byte key reused exactly");
    require(cache.statistics().hits == 2 && cache.size() == 3 && cache.storedKeyBytes() == 18, "exact cache statistics");
    const auto before = calls;
    BlockerBaseCache countBound(1,100,100);
    countBound.get("a",resolve); countBound.get("b",resolve); countBound.get("b",resolve); countBound.get("a",resolve);
    require(calls == before+3 && countBound.size() == 1 && countBound.statistics().uncached == 2,
            "entry bound falls back without evicting earlier IDs");
    BlockerBaseCache byteBound(10,5,4);
    byteBound.get("abc",resolve); byteBound.get("de",resolve); byteBound.get("f",resolve); byteBound.get("12345",resolve);
    require(byteBound.size() == 2 && byteBound.storedKeyBytes() == 5 && byteBound.statistics().uncached == 2,
            "total byte and individual key bounds retain exact fallback behavior");
    BlockerBaseCache disabled(0,0,0);
    require(disabled.get("tree",resolve).radius == 4 && disabled.size() == 0 && disabled.statistics().uncached == 1,
            "zero cache capacity still resolves requested key");
    BlockerBaseCache throwing;
    bool failed = false;
    try { throwing.get("bad",[](const auto&) -> BlockerBaseProperties { throw std::runtime_error("intentional"); }); }
    catch (const std::runtime_error&) { failed = true; }
    require(failed && throwing.size() == 0 && throwing.storedKeyBytes() == 0, "failed resolver cannot poison cached identity");
    require(throwing.get("bad",resolve).radius == 3 && throwing.size() == 1, "resolver recovers after exception");
    std::string huge(BlockerBaseCache::MaxSingleKeyBytes+1,'x');
    require(cache.get(huge,resolve).radius == huge.size() && cache.size() == 3, "default individual key ceiling enforced");
}

void policiesAndModes() {
    const auto cfg = configuration();
    Context context;
    const auto explicitModel = model(true,false,false);
    const auto visualModel = model(false,true,false);
    const auto combinedModel = model(true,false,true);
    context.statics = {{"terrain_rock_ac_01","rock.nif"},{"ex_tree_01","tree.nif"},
        {"flora_bush_01","plant.nif"},{"ex_house_01","shared.nif"},{"ex_misc_01","shared.nif"},
        {"custom_unmatched","rock.nif"},{"terrain_rock_ac_02","broken-combined.nif"},
        {"ex_nograss_small","shared.nif"},{"ex_bridge_pillar","rock.nif"}};
    context.doors["door_exit_01"] = "door.nif";
    context.models = {{{"rock.nif",true,true},combinedModel},{{"tree.nif",false,false},explicitModel},
        {{"shared.nif",true,false},visualModel},{{"shared.nif",false,false},explicitModel},
        {{"door.nif",true,false},visualModel},{{"broken-combined.nif",false,false},explicitModel}};
    BlockerBaseCache cache;
    const auto resolve = [&](const std::string& id) { return context.resolve(cfg,id); };
    const auto& ignored = cache.get("grass_generated_001",resolve);
    require(ignored.disposition == D::Skipped, "unmatched generated grass remains a negative decision");
    for (unsigned i=0;i<1000;++i) cache.get("grass_generated_001",resolve);
    require(context.staticQueries == 1 && context.modelRequests.empty(), "negative decisions avoid all repeated metadata and model work");
    const auto& rock = cache.get("terrain_rock_ac_01",resolve);
    require(rock.disposition == D::Blocker && rock.radius == 400 && rock.footprint && rock.geometryCandidate
            && rock.model == combinedModel && rock.architecture == ArchitectureClearance::None, "rock footprint uses combined visible and explicit mode");
    const auto& tree = cache.get("ex_tree_01",resolve);
    require(tree.radius == 24 && tree.patchPadding == 11 && tree.scaleDownVegetation && tree.model == explicitModel,
            "tree settings retained before per-reference scale");
    const auto& flora = cache.get("flora_bush_01",resolve);
    require(flora.smallFlora && flora.radius == 9 && flora.patchPadding == 4 && flora.scaleDownVegetation
            && !flora.geometryCandidate && !flora.model, "small flora retains independent legacy policy");
    const auto& house = cache.get("ex_house_01",resolve);
    require(house.architecture == ArchitectureClearance::Building && house.model == visualModel && !house.genericExplicit,
            "building permits existing visual fallback");
    const auto& generic = cache.get("ex_misc_01",resolve);
    require(generic.architecture == ArchitectureClearance::Surface && generic.genericExplicit && generic.model == explicitModel,
            "same path with another base ID retains explicit-only mode");
    const auto& door = cache.get("door_exit_01",resolve);
    require(door.architecture == ArchitectureClearance::Surface && door.model == visualModel && *door.modelPath == "door.nif",
            "door lookup stays distinct from STAT lookup");
    const auto& renamed = cache.get("custom_unmatched",resolve);
    require(renamed.radius == 400 && renamed.footprint && renamed.model == combinedModel, "model-named rock fallback retained");
    const auto beforeFallback = context.modelRequests.size();
    const auto& collisionOnly = cache.get("terrain_rock_ac_02",resolve);
    require(collisionOnly.footprint && collisionOnly.model == explicitModel && context.modelRequests.size() == beforeFallback+2,
            "unsupported combined footprint retries explicit-only parser mode once");
    cache.get("terrain_rock_ac_02",resolve);
    require(context.modelRequests.size() == beforeFallback+2, "footprint fallback result is reusable");
    const auto& marker = cache.get("ex_nograss_small",resolve);
    require(marker.radius == 120 && marker.patchPadding == 30 && !marker.geometryCandidate, "explicit no-grass marker retains its margin");
    require(cache.get("ex_bridge_pillar",resolve).disposition == D::Skipped, "legacy skips still precede model-based footprint");
    const auto& missing = cache.get("ex_house_missing",resolve);
    require(missing.geometryCandidate && !missing.model && !missing.modelPath, "missing model remains a per-reference legacy fallback");
    const auto modelCalls = context.modelRequests.size();
    const auto& noSolid = context.resolve(cfg,"ex_tree_01",false);
    require(noSolid.radius == 24 && !noSolid.geometryCandidate && !noSolid.model && context.modelRequests.size() == modelCalls,
            "disabled solid feature never calls resolver");

    Context organic;
    organic.containers["flora_bush_01"] = {.id="flora_bush_01",.model="x/flora_bush.nif",.flags=9,
        .deleted=false,.valid=true,.ambiguousIdentity=false,.candidateIds={}};
    const auto organicCfg = configuration(true);
    const auto organicResolve = [&](const std::string& id) { return organic.resolve(organicCfg,id); };
    {
        BlockerBaseCache organicCache;
        require(organicCache.get("flora_bush_01",organicResolve).disposition == D::OrganicPlant, "positive organic metadata exemption retained");
        organicCache.get("flora_bush_01",organicResolve);
        require(organic.containerQueries == 1, "organic metadata lookup reused without counting references here");
    }
    organic.containers["flora_bush_01"].deleted = true;
    BlockerBaseCache nextGeneration;
    require(nextGeneration.get("flora_bush_01",organicResolve).disposition == D::Blocker, "new generation resolves deleted metadata independently");
    const auto changedCfg = configuration(false,false,false,61);
    BlockerBaseCache changedSettings;
    const auto changedResolve = [&](const std::string& id) { return context.resolve(changedCfg,id); };
    require(changedSettings.get("ex_tree_01",changedResolve).radius == 61, "configuration change cannot reuse an earlier generation's radius");
    require(changedSettings.get("custom_unmatched",changedResolve).disposition == D::Skipped, "disabled footprint does not reuse prior model-derived radius");
    require(changedSettings.get("ex_house_01",changedResolve).architecture == ArchitectureClearance::None,
            "architecture setting belongs to the generation context");

    // A visual-only response cannot establish generic explicit collision.
    Context invalid; invalid.statics["ex_misc_01"]="shared.nif";
    invalid.models[std::tuple("shared.nif",false,false)] = visualModel;
    require(!invalid.resolve(cfg,"ex_misc_01").model, "generic mode rejects unsupported visual-only geometry");
    auto empty = std::make_shared<SolidModel>(); empty->hasExplicitCollision = true; empty->collisionBounds.valid = true;
    invalid.models[std::tuple("shared.nif",false,false)] = empty;
    require(!invalid.resolve(cfg,"ex_misc_01").model, "empty collision geometry is not promoted to a solid");
}

void repeatedBaseBenchmark() {
    const auto cfg = configuration(true);
    Context context;
    context.statics["ex_tree_01"]="tree.nif";
    context.models[std::tuple("tree.nif",false,false)] = model(true,false,false);
    const std::vector<std::string> ids{"generated_grass_a","generated_grass_b","ex_tree_01","ex_house_missing"};
    constexpr unsigned count = 200000;
    const auto signature = [](const BlockerBaseProperties& p) {
        return static_cast<std::uint64_t>(p.disposition) + std::bit_cast<std::uint32_t>(p.radius)
            + (static_cast<std::uint64_t>(p.geometryCandidate)<<40) + (static_cast<std::uint64_t>(!!p.model)<<48);
    };
    std::uint64_t oldSum = 0, cachedSum = 0;
    const auto first = std::chrono::steady_clock::now();
    for (unsigned i=0;i<count;++i) oldSum += signature(context.resolve(cfg,ids[i%ids.size()]));
    const auto second = std::chrono::steady_clock::now();
    const auto oldMetadata = context.staticQueries, oldModels = context.modelRequests.size();
    context.staticQueries = 0; context.modelRequests.clear();
    BlockerBaseCache cache;
    const auto resolve = [&](const std::string& id) { return context.resolve(cfg,id); };
    for (unsigned i=0;i<count;++i) cachedSum += signature(cache.get(ids[i%ids.size()],resolve));
    const auto third = std::chrono::steady_clock::now();
    require(oldSum == cachedSum, "repeated base resolution preserves descriptor checksum");
    require(oldMetadata == count && context.staticQueries == ids.size() && cache.statistics().hits == count-ids.size(),
            "metadata work is proportional to distinct IDs rather than references");
    require(oldModels == count/ids.size() && context.modelRequests.size() == 1, "parsed model lookup not repeated per reference");
    std::cout << "Base-resolution microbenchmark: " << count << " references, " << ids.size()
              << " exact IDs; uncached=" << std::chrono::duration<double>(second-first).count()
              << "s cached=" << std::chrono::duration<double>(third-second).count()
              << "s; metadata calls=" << oldMetadata << " -> " << context.staticQueries
              << ", model calls=" << oldModels << " -> " << context.modelRequests.size()
              << ". Synthetic descriptor work only; not full-index or user-runtime prediction.\n";
}
}
int main() {
    try {
        boundedExactKeys(); policiesAndModes(); repeatedBaseBenchmark();
        std::cout << "Blocker base cache regression: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Blocker base cache regression failed after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
