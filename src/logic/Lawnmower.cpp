#include "Lawnmower.h"

#include <algorithm>
#include <cctype>
#include <vector>

namespace {
static std::string asciiLowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

static bool containsAnyToken(const std::string& value, const std::vector<std::string>& tokens) {
    for (const auto& token: tokens) {
        if (value.find(token) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Ported from acidzebra's Lawnmower 1.6 reference-id radius tables.
// The original script compares lower-case placed reference IDs, then either
// skips the ref or cuts grass within the configured radius.
static const std::vector<std::string> skipList = {
        "bridge","invis","collis","log","wreck","ship","boat","mist","sound","teleport","trigger","thiefdoor","steam","beartrap","marker","fauna","fx","forcefield","ranched","scrib","_ase_","rp_","plx_","_fau_","_cre_","cr_","lvl_","_lev+","_lev-","_cattle","_sleep","_und_","bm_ex_fel","bm_ex_hirf","bm_ex_moem","bm_ex_reav","wolf","bm_ex_isin","bm_ex_riek","kwama","crab","t_sky_stat_","t_sky_rstat","sp_stat_","berserk","terrain_rock_wg_06","terrain_rock_wg_04","terrain_rock_wg_11","terrain_rock_wg_13"
};
static const std::vector<std::string> smallList = {
        "tree","parasol","railing","flora","dwrv_block","rubble","nograss_small","plant"
};
static const std::vector<std::string> largeList = {
        "strongh","pylon","portal","ex_velothi","entrance","foundation","entr_","terrwater","necrom","temple","fort","doomstone","lava","canton","altar","palace","tower","_keep","fire","tent","statue","nograss_large","striderport","bcom_gnisis_rock","terrain_rock_wg_09","terrain_rock_wg_10","terrain_rock_wg_12"
};
static const std::vector<std::string> mediumList = {
        "ex_","house","building","shack","ruin","bw_hlaal","door","_d_","docks","gate","grate","waterfall","_x_","well","dae","stair","steps","bazaar","platf","tomb","exit","harbor","shrine","menhir","nograss_medium","pillar","terrain_rock_rm_12","terrain_rock_wg_05","terrain_rock_wg_07","terrain_rock_wg_08","terrain_rock_ac_10","terrain_rock_ac_11","terrain_rock_ac_12"
};
static const std::vector<std::string> xlList = {"nograss_xl"};
static const std::vector<std::string> xxlList = {"nograss_xxl"};

bool hasProtectedToken(const std::string& value) {
    // The legacy small category is checked first. Protect structural collisions
    // explicitly instead of allowing a flora/plant substring to override them.
    static const std::vector<std::string> protectedSmall = {
        "tree", "parasol", "railing", "dwrv_block", "rubble", "nograss", "rock", "boulder"
    };
    return containsAnyToken(value, protectedSmall) || containsAnyToken(value, largeList)
        || containsAnyToken(value, mediumList) || containsAnyToken(value, xlList)
        || containsAnyToken(value, xxlList);
}

bool hasProtectedVegetationToken(const std::string& value) {
    // Generic exterior/style prefixes do not make vegetation structural, but
    // mixed IDs must not shrink fences, planters, buildings or rock buffers.
    static const std::vector<std::string> protectedVegetation = {
        "railing", "fence", "wall", "palisade", "balustrade", "dwrv_block", "rubble", "nograss", "rock", "boulder", "street",
        "house", "building", "shack", "ruin", "door", "docks", "gate", "grate",
        "waterfall", "well", "stair", "steps", "bazaar", "platf", "tomb", "exit",
        "harbor", "shrine", "menhir", "pillar", "planter", "plantation", "ambush"
    };
    return containsAnyToken(value, protectedVegetation) || containsAnyToken(value, largeList);
}
}

std::optional<float> getLawnmowerRadiusForRefId(const std::string& refId) {
    const auto ref = asciiLowerCopy(refId);
    if (containsAnyToken(ref, skipList)) return std::nullopt;
    if (containsAnyToken(ref, smallList)) return 120.0f;
    if (containsAnyToken(ref, largeList)) return 600.0f;
    if (containsAnyToken(ref, mediumList)) return 400.0f;
    if (containsAnyToken(ref, xlList)) return 1000.0f;
    if (containsAnyToken(ref, xxlList)) return 2000.0f;
    return std::nullopt;
}

bool isLawnmowerTreeRefId(const std::string& refId) {
    const auto ref = asciiLowerCopy(refId);
    if (containsAnyToken(ref, skipList)) return false;
    if (ref.find("tree") == std::string::npos && ref.find("parasol") == std::string::npos) return false;

    // Keep the legacy radius for ambiguous tree-house, rock, railing and
    // explicit no-grass IDs. Generic exterior/style tokens (ex_, _d_, _x_, dae,
    // bw_hlaal) alone do not make a tree into a building.
    static const std::vector<std::string> protectedTree = {
        "railing", "dwrv_block", "rubble", "nograss", "rock", "boulder", "street",
        "house", "building", "shack", "ruin", "door", "docks", "gate", "grate",
        "waterfall", "well", "stair", "steps", "bazaar", "platf", "tomb", "exit",
        "harbor", "shrine", "menhir", "pillar"
    };
    return !containsAnyToken(ref, protectedTree) && !containsAnyToken(ref, largeList);
}

bool isLawnmowerRockRefId(const std::string& refId) {
    const auto ref = asciiLowerCopy(refId);
    if (containsAnyToken(ref, skipList)) return false;
    static const std::vector<std::string> protectedRock = {
        "nograss", "house", "building", "shack", "door", "gate", "temple", "statue", "planter"
    };
    if (containsAnyToken(ref, protectedRock)) return false;
    if (ref.rfind("terrain_rock_", 0) == 0) return true;

    // Do not identify unrelated words such as "rockwell" or "bedrock" as
    // rocks. Numeric mesh variants (rock01) and separator-delimited names are
    // accepted, as are the ordinary plural forms.
    for (const auto& token: {std::string("rock"), std::string("rocks"),
                            std::string("boulder"), std::string("boulders")}) {
        for (auto at = ref.find(token); at != std::string::npos; at = ref.find(token, at + 1)) {
            const auto end = at + token.size();
            const bool leftBoundary = at == 0 || !std::isalnum(static_cast<unsigned char>(ref[at - 1]));
            const bool rightBoundary = end == ref.size() || !std::isalpha(static_cast<unsigned char>(ref[end]));
            if (leftBoundary && rightBoundary) return true;
        }
    }
    return false;
}

bool isLawnmowerFootprintStatic(const std::string& refId, const std::string& modelPath) {
    const auto ref = asciiLowerCopy(refId);
    const auto mesh = asciiLowerCopy(modelPath.substr(modelPath.find_last_of("/\\") + 1));
    if (containsAnyToken(ref, skipList) || containsAnyToken(mesh, skipList)) return false;
    static const std::vector<std::string> excluded = {
        "nograss", "tree", "parasol", "flora", "plant", "grass", "bush", "fern", "flower",
        "wall", "fence", "railing", "palisade", "house", "building", "shack", "door", "gate",
        "arch", "bridge", "docks", "temple", "tower", "stairs", "steps", "platf", "foundation", "water"
    };
    if (containsAnyToken(ref, excluded) || containsAnyToken(mesh, excluded)) return false;
    if (isLawnmowerRockRefId(ref) || isLawnmowerRockRefId(mesh)) return true;
    // These solid props already have a legacy or architecture exclusion in
    // most load orders. Do not use the projected policy for arbitrary props.
    static const std::vector<std::string> compact = {"rubble", "menhir", "pillar", "statue", "dwrv_block"};
    return containsAnyToken(ref, compact) || containsAnyToken(mesh, compact);
}

ArchitectureClearance getArchitectureClearance(const std::string& refId,
    const std::string& modelPath, bool isDoor) {
    const auto ref = asciiLowerCopy(refId);
    const auto model = asciiLowerCopy(modelPath.substr(modelPath.find_last_of("/\\") + 1));
    if (!getLawnmowerRadiusForRefId(refId) || containsAnyToken(ref, skipList)
        || ref.find("nograss") != std::string::npos || model.find("nograss") != std::string::npos
        || isLawnmowerTreeRefId(refId) || isLawnmowerRockRefId(refId)
        || isLawnmowerSmallFloraRefId(refId)) return ArchitectureClearance::None;
    const auto matches = [&](const std::vector<std::string>& tokens) {
        return containsAnyToken(ref, tokens) || containsAnyToken(model, tokens);
    };
    // Real doors and narrow/open structures must not project a roof footprint.
    if (isDoor) return ArchitectureClearance::Surface;
    static const std::vector<std::string> narrow = {
        "wall", "fence", "railing", "palisade", "balustrade", "door", "gate", "archway"
    };
    static const std::vector<std::string> buildings = {
        "house", "building", "bldg", "shack", "manor", "temple", "palace", "canton",
        "strongh", "fort", "tower", "_keep", "gatehouse", "_hut", "hut_"
    };
    static const std::vector<std::string> surfaces = {
        "foundation", "stair", "steps", "platf", "pillar", "ruin", "entrance",
        "dwrv_block", "rubble", "grate", "well", "shrine", "menhir", "statue", "altar"
    };
    // A wall or door belonging to a house is still a narrow piece. Gatehouses
    // are the exception, since the name describes a complete building.
    if (matches({"gatehouse"})) return ArchitectureClearance::Building;
    if (matches(narrow)) return ArchitectureClearance::Surface;
    if (matches(buildings)) return ArchitectureClearance::Building;
    if (matches(surfaces)) return ArchitectureClearance::Surface;
    return ArchitectureClearance::None;
}

bool isExplicitNoGrassRefId(const std::string& refId) {
    return asciiLowerCopy(refId).find("nograss") != std::string::npos;
}

bool canUseGenericExplicitClearance(const std::string& refId, const std::string& modelPath) {
    const auto ref = asciiLowerCopy(refId);
    const auto model = asciiLowerCopy(modelPath);
    return getLawnmowerRadiusForRefId(refId).has_value() && !containsAnyToken(ref, skipList)
        && ref.find("nograss") == std::string::npos && model.find("nograss") == std::string::npos
        && !isLawnmowerTreeRefId(refId) && !isLawnmowerRockRefId(refId) && !isLawnmowerSmallFloraRefId(refId);
}

bool isLawnmowerSmallFloraRefId(const std::string& refId) {
    const auto radius = getLawnmowerRadiusForRefId(refId);
    if (!radius.has_value() || radius.value() != 120.0f) return false;
    const auto ref = asciiLowerCopy(refId);
    if (ref.find("flora") == std::string::npos && ref.find("plant") == std::string::npos) return false;
    static const std::vector<std::string> smallVegetation = {
        "bush", "shrub", "fern", "grass", "sapling", "bonsai", "flower", "herb", "clover", "moss", "reed"
    };
    return containsAnyToken(ref, smallVegetation) && !hasProtectedVegetationToken(ref);
}

bool isLawnmowerVegetationRefId(const std::string& refId) {
    return isLawnmowerSmallFloraRefId(refId)
        || (isLawnmowerTreeRefId(refId) && !hasProtectedVegetationToken(asciiLowerCopy(refId)));
}

bool shouldIgnoreOrganicPlant(const std::string& refId, const ContainerMetadata* metadata) {
    if (metadata == nullptr || !metadata->valid || metadata->deleted || (metadata->flags & 1u) == 0)
        return false;
    if (normalizeContainerId(refId) != normalizeContainerId(metadata->id)) return false;
    const auto radius = getLawnmowerRadiusForRefId(refId);
    if (!radius.has_value() || radius.value() != 120.0f) return false;
    const auto ref = asciiLowerCopy(refId);
    if (ref.find("flora") == std::string::npos && ref.find("plant") == std::string::npos) return false;
    // A generic flora ID may still point at a protected tree/structure model.
    return !metadata->model.empty() && !hasProtectedToken(ref)
        && !hasProtectedToken(asciiLowerCopy(metadata->model));
}
