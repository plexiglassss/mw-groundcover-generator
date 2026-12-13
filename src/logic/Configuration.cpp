#include "logic/WriteControl.h"
#include "Configuration.h"

#include <cmath>

#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/ini_parser.hpp>

typedef boost::property_tree::basic_ptree<std::string, std::string> StringPropertyTree;

template<class T>
inline std::optional<T> boostOptionalToStdOptional(boost::optional<T>&& opt) {
    if (opt) {
        return std::move(opt.value());
    } else {
        return std::nullopt;
    }
}

Selector parseSelector(const std::string& sectionName) {
    auto delim = sectionName.find(':');
    if (delim == std::string::npos) {
        return Selector(sectionName);
    } else {
        return Selector(sectionName.substr(0, delim), sectionName.substr(delim+1));
    }
}

static Bounds getBounds(
        const std::string& minKey,
        const std::string& maxKey,
        const StringPropertyTree& sectionProperties,
        float defaultMin,
        float defaultMax
) {
    return Bounds {
            .min = sectionProperties.get<float>(minKey, defaultMin),
            .max = sectionProperties.get<float>(maxKey, defaultMax),
    };
}


static boost::optional<Bounds> getOptBounds(
        const std::string& minKey,
        const std::string& maxKey,
        const StringPropertyTree& sectionProperties
) {
    auto min = sectionProperties.get_optional<float>(minKey);
    auto max = sectionProperties.get_optional<float>(maxKey);

    if (min.has_value() && max.has_value()) {
        return Bounds {
                .min = min.get(),
                .max = max.get(),
        };
    }
    return boost::none;
}

static float getSolidClearance(const std::string& sectionName,
        const StringPropertyTree& properties, const std::vector<std::string>& keys) {
    for (const auto& key: keys) {
        if (!properties.get_optional<std::string>(key).has_value()) continue;
        const auto value = properties.get_optional<float>(key);
        if (!value.has_value() || !std::isfinite(value.value()) || value.value() < 0.0f) {
            throw std::runtime_error("Invalid configuration in section " + sectionName
                + ". " + key + " must be finite and nonnegative");
        }
        return value.value();
    }
    return 0.0f;
}

std::vector<ObjectPlacementPossibility> getPlacements(const std::string& sectionName, const StringPropertyTree& sectionProperties) {
    float sumOfChances = 0;
    for(int i = 0;; ++i) {
        auto chance = sectionProperties.get_optional<int>("sChance" + std::to_string(i));
        if (!chance.has_value()) {
            break;
        }
        sumOfChances += static_cast<float>(chance.value());
    }

    std::vector<ObjectPlacementPossibility> placements;
    for(int i = 0;; ++i) {
        std::string strI = std::to_string(i);
        auto chance = sectionProperties.get_optional<int>("sChance" + strI);
        if (!chance.has_value()) {
            break;
        }

        auto mesh = sectionProperties.get_optional<std::string>("sMesh" + strI);
        auto id = sectionProperties.get_optional<std::string>("sId" + strI);

        if (!mesh.has_value() && !id.has_value()) {
            throw std::runtime_error("Invalid configuration in section " + sectionName + ". sMesh or sId must be defined");
        } else if (mesh.has_value() && id.has_value()) {
            if (!id->empty()) {
                throw std::runtime_error("Invalid configuration in section " + sectionName + ". sMesh or sId cannot both be defined");
            }
        }

        placements.push_back(ObjectPlacementPossibility{
                .idOrMesh = id.has_value() && !id.value().empty() ? std::variant<ObjectId, Mesh>(ObjectId(id.value())) : std::variant<ObjectId, Mesh>(Mesh(mesh.value())),
                // Technically dividing by the sum of chances is not required, but might make it more obvious what is
                // going on in the logged configuration
                .chance = static_cast<float>(chance.value()) / sumOfChances,

                .alignToNormal = sectionProperties.get_optional<bool>("bAlignObjectNormalToGround" + strI)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get<bool>("bAlignObjectNormalToGround", true); }),
                .heights = getOptBounds("fMinHeight" + strI, "fMaxHeight" + strI, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fMinHeight", "fMaxHeight", sectionProperties, -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity()); }),
                .positionRandomization = getOptBounds("fPosMin" + strI, "fPosMax" + strI, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fPosMin", "fPosMax", sectionProperties, 0, 0); }),
                .scaleRandomization = getOptBounds("fSclMin" + strI, "fSclMax" + strI, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fSclMin", "fSclMax", sectionProperties, 1, 1); }),
                .minimumAngle = Angle::fromDegrees(sectionProperties.get_optional<float>("fMinimumAngle" + strI)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get("fMinimumAngle", 0); })),
                .maximumAngle = Angle::fromDegrees(sectionProperties.get_optional<float>("fMaximumAngle" + strI)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get("fMaximumAngle", 180); })),
                .solidClearance = getSolidClearance(sectionName, sectionProperties,
                        {"fSolidClearance" + strI, "fSolidClearance"}),

        });
    }
    return placements;
}

static boost::optional<Bounds> getPatchOptBounds(
        const std::string& minKeyPrefix,
        const std::string& maxKeyPrefix,
        int patchIndex,
        int placementIndex,
        const StringPropertyTree& sectionProperties
) {
    const auto suffix = std::to_string(patchIndex) + "_" + std::to_string(placementIndex);
    auto min = sectionProperties.get_optional<float>(minKeyPrefix + suffix);
    auto max = sectionProperties.get_optional<float>(maxKeyPrefix + suffix);

    if (min.has_value() && max.has_value()) {
        return Bounds{.min = min.value(), .max = max.value()};
    }
    return boost::none;
}

static boost::optional<Bounds> getPatchOptBoundsWithPatchFallback(
        const std::string& minKeyPrefix,
        const std::string& maxKeyPrefix,
        int patchIndex,
        int placementIndex,
        const StringPropertyTree& sectionProperties
) {
    // Most patch overrides are per patch-mesh, e.g. fPatchSclMin0_1.
    // Position randomization also supports a whole-cluster fallback,
    // e.g. fPatchPosMin0/fPatchPosMax0, before falling back to the parent
    // texture section fPosMin/fPosMax.
    auto perPlacement = getPatchOptBounds(minKeyPrefix, maxKeyPrefix, patchIndex, placementIndex, sectionProperties);
    if (perPlacement.has_value()) {
        return perPlacement;
    }

    const auto patchSuffix = std::to_string(patchIndex);
    auto min = sectionProperties.get_optional<float>(minKeyPrefix + patchSuffix);
    auto max = sectionProperties.get_optional<float>(maxKeyPrefix + patchSuffix);
    if (min.has_value() && max.has_value()) {
        return Bounds{.min = min.value(), .max = max.value()};
    }

    return boost::none;
}

std::vector<ObjectPlacementPossibility> getPatchPlacements(
        const std::string& sectionName,
        const StringPropertyTree& sectionProperties,
        int patchIndex
) {
    float sumOfChances = 0;
    for (int i = 0;; ++i) {
        const auto suffix = std::to_string(patchIndex) + "_" + std::to_string(i);
        auto chance = sectionProperties.get_optional<int>("sPatchChance" + suffix);
        if (!chance.has_value()) {
            break;
        }
        sumOfChances += static_cast<float>(chance.value());
    }

    std::vector<ObjectPlacementPossibility> placements;
    for (int i = 0;; ++i) {
        const auto suffix = std::to_string(patchIndex) + "_" + std::to_string(i);
        auto chance = sectionProperties.get_optional<int>("sPatchChance" + suffix);
        if (!chance.has_value()) {
            break;
        }

        auto mesh = sectionProperties.get_optional<std::string>("sPatchMesh" + suffix);
        auto id = sectionProperties.get_optional<std::string>("sPatchId" + suffix);

        if (!mesh.has_value() && !id.has_value()) {
            throw std::runtime_error("Invalid configuration in section " + sectionName + ". sPatchMesh" + suffix + " or sPatchId" + suffix + " must be defined");
        } else if (mesh.has_value() && id.has_value()) {
            if (!id->empty()) {
                throw std::runtime_error("Invalid configuration in section " + sectionName + ". sPatchMesh" + suffix + " and sPatchId" + suffix + " cannot both be defined");
            }
        }

        placements.push_back(ObjectPlacementPossibility{
                .idOrMesh = id.has_value() && !id.value().empty() ? std::variant<ObjectId, Mesh>(ObjectId(id.value())) : std::variant<ObjectId, Mesh>(Mesh(mesh.value())),
                .chance = static_cast<float>(chance.value()) / sumOfChances,

                .alignToNormal = sectionProperties.get_optional<bool>("bPatchAlignObjectNormalToGround" + suffix)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get<bool>("bAlignObjectNormalToGround", true); }),
                .heights = getPatchOptBounds("fPatchMinHeight", "fPatchMaxHeight", patchIndex, i, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fMinHeight", "fMaxHeight", sectionProperties, -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity()); }),
                .positionRandomization = getPatchOptBoundsWithPatchFallback("fPatchPosMin", "fPatchPosMax", patchIndex, i, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fPosMin", "fPosMax", sectionProperties, 0, 0); }),
                .scaleRandomization = getPatchOptBounds("fPatchSclMin", "fPatchSclMax", patchIndex, i, sectionProperties)
                        .value_or_eval([&sectionProperties] { return getBounds("fSclMin", "fSclMax", sectionProperties, 1, 1); }),
                .minimumAngle = Angle::fromDegrees(sectionProperties.get_optional<float>("fPatchMinimumAngle" + suffix)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get("fMinimumAngle", 0); })),
                .maximumAngle = Angle::fromDegrees(sectionProperties.get_optional<float>("fPatchMaximumAngle" + suffix)
                        .value_or_eval([&sectionProperties] { return sectionProperties.get("fMaximumAngle", 180); })),
                .solidClearance = getSolidClearance(sectionName, sectionProperties,
                        {"fPatchSolidClearance" + suffix, "fPatchSolidClearance" + std::to_string(patchIndex), "fSolidClearance"}),

        });
    }
    return placements;
}


static std::vector<std::string> getStringList(const std::string& keyPrefix, const StringPropertyTree& sectionProperties) {
    std::vector<std::string> result;
    for (int i = 0;; ++i) {
        auto value = sectionProperties.get_optional<std::string>(keyPrefix + std::to_string(i));
        if (!value.has_value()) {
            break;
        }
        result.push_back(value.value());
    }
    return result;
}

static float sparseTileChance(const std::string& section, const StringPropertyTree& properties,
        const std::string& key, int gap) {
    const float defaultChance = gap > 512 ? 512.0f / static_cast<float>(gap) : 1.0f;
    const auto text = properties.get_optional<std::string>(key);
    if (!text) return defaultChance;
    const auto parsed = properties.get_optional<float>(key);
    if (!parsed || !std::isfinite(*parsed) || *parsed < 0.0f || *parsed > 1.0f)
        throw std::runtime_error("Invalid " + key + " (expected 0..1) in section " + section);
    return *parsed;
}

std::vector<PatchPlacementGroup> getPatches(
        const std::shared_ptr<spdlog::logger>& logger,
        const std::string& sectionName,
        const StringPropertyTree& sectionProperties,
        int parentGap
) {
    std::vector<PatchPlacementGroup> patches;

    for (int i = 0;; ++i) {
        const auto strI = std::to_string(i);
        const bool hasAnyPatchKey =
                sectionProperties.get_optional<bool>("bPatch" + strI).has_value() ||
                sectionProperties.get_optional<std::string>("sPatchName" + strI).has_value() ||
                sectionProperties.get_optional<int>("iPatchGap" + strI).has_value() ||
                sectionProperties.get_optional<float>("fPatchChance" + strI).has_value() ||
                sectionProperties.get_optional<float>("fPatchPosMin" + strI).has_value() ||
                sectionProperties.get_optional<float>("fPatchPosMax" + strI).has_value() ||
                sectionProperties.get_optional<int>("sPatchChance" + strI + "_0").has_value();

        if (!hasAnyPatchKey) {
            break;
        }

        if (!sectionProperties.get<bool>("bPatch" + strI, true)) {
            continue;
        }

        auto placements = getPatchPlacements(sectionName, sectionProperties, i);
        if (placements.empty()) {
            logger->warn("Patch {} in section {} had no sPatchChance{}_0 / sPatchMesh{}_0 placements and will be ignored", i, sectionName, i, i);
            continue;
        }

        const int patchGap = sectionProperties.get<int>("iPatchGap" + strI, parentGap);
        patches.push_back(PatchPlacementGroup{
                .name = sectionProperties.get<std::string>("sPatchName" + strI, sectionName + "_patch_" + strI),
                .cellSize = sectionProperties.get<int>("iPatchCellSize" + strI, 1024),
                .gap = patchGap,
                .sparseTileChance = sparseTileChance(sectionName, sectionProperties, "fPatchSparseTileChance" + strI, patchGap),
                .chance = sectionProperties.get<float>("fPatchChance" + strI, 0.05f),
                .radius = getBounds("fPatchRadiusMin" + strI, "fPatchRadiusMax" + strI, sectionProperties, 220, 420),
                .noise = sectionProperties.get<float>("fPatchNoise" + strI, 0.0f),
                .suppressBase = sectionProperties.get<bool>("bPatchSuppressBase" + strI, true),
                .placements = placements,
        });
    }

    return patches;
}


std::vector<PlacementExclusions> getExclusions(const std::string& sectionName, const StringPropertyTree& sectionProperties) {
    std::vector<PlacementExclusions> exclusions;
    for(int i = 0;; i++) {
        auto excludedTexture = sectionProperties.get_optional<std::string>("sBan" + std::to_string(i));
        if (!excludedTexture.has_value()) {
            break;
        }
        boost::optional<int> offset = sectionProperties.get_optional<int>("iBanOff" + std::to_string(i));
        if (!offset.has_value()) {
            throw std::runtime_error("Invalid configuration in section " + sectionName + ". iBanOff" + std::to_string(i) + " must be defined" );
        }

        exclusions.push_back({
            .texture = excludedTexture.value(),
            .distanceFromTexture = offset.value(),
        });
    }
    return exclusions;
}

static std::optional<float> getNonnegativeFiniteGlobalFloat(const StringPropertyTree& pt,
        const std::string& key) {
    const auto property = pt.get_child_optional("global." + key);
    if (!property.has_value()) return std::nullopt;
    const auto error = "Invalid configuration in section global. " + key
        + " must be a finite, nonnegative number";
    float value;
    try {
        value = property->get_value<float>();
    } catch (const boost::property_tree::ptree_bad_data&) {
        throw std::runtime_error(error);
    }
    if (!std::isfinite(value) || value < 0.0f) throw std::runtime_error(error);
    return value;
}

Configuration loadConfigurationFromIni(const std::shared_ptr<spdlog::logger> logger, const std::filesystem::path& path) {
    std::map<Selector, Behaviour> configuration;

    boost::property_tree::ptree pt;
    try {
        boost::property_tree::ini_parser::read_ini(path.string(), pt);
    } catch (boost::property_tree::ini_parser_error& e) {
        std::throw_with_nested(std::runtime_error("Failed to load ini file at " + path.string()));
    }

    const bool globalBlendNeighborTextures = pt.get<bool>("global.bBlendNeighborTextures", false);

    for (auto& section : pt) {
        writeCheckpoint();
        if (section.first == "global") {
            continue;
        }
        auto selector = parseSelector(section.first);
        auto sectionProperties = section.second;

        if (!sectionProperties.get<bool>("bPlaceGrass", true)) {
            configuration.emplace(selector, Behaviour { .placeMeshesBehaviour = std::nullopt });
            continue;
        }

        int gap;
        try {
            gap = sectionProperties.get<int>("iGap");
        } catch (boost::property_tree::ptree_bad_path& e) {
            std::throw_with_nested(std::runtime_error("Failed to read property iGap in section " + section.first + " in the file " + path.string()));
        }

        if (gap <= 0) throw std::runtime_error("iGap must be positive in section " + section.first);
        PlaceMeshesBehaviour behavior = {
                .clump = sectionProperties.get<bool>("bRandClump", false),
                .gap = gap,
                .sparseTileChance = sparseTileChance(section.first, sectionProperties, "fSparseTileChance", gap),
                .zOffset = boostOptionalToStdOptional(sectionProperties.get_optional<float>("iZPositionModifier")),
                .placements = getPlacements(section.first, sectionProperties),
                .exclusions = getExclusions(section.first, sectionProperties),
                .patches = getPatches(logger, section.first, sectionProperties, gap),
                .textureEdgeFadeDistance = sectionProperties.get<float>("fTextureEdgeFadeDistance", 0.0f),
                .textureEdgeFadeMinChance = sectionProperties.get<float>("fTextureEdgeFadeMinChance", 0.15f),
                .blendNeighborTextures = sectionProperties.get<bool>("bBlendNeighborTextures", globalBlendNeighborTextures),
                .blendNeighborRadius = sectionProperties.get<float>("fBlendNeighborRadius", 320.0f),
                .blendNeighborChanceMax = sectionProperties.get<float>("fBlendNeighborChanceMax", 0.35f),
                .blendNeighborAllow = getStringList("sBlendNeighborAllow", sectionProperties),
        };

        if (behavior.placements.empty()) {
            logger->warn("No placements found for section {} in {}. This will be ignored", section.first, path.string());
        } else {
            configuration.emplace(selector, Behaviour{.placeMeshesBehaviour = std::make_optional(behavior)});
        }
    }

    return Configuration(
            configuration,
            pt.get<int>("global.iZPositionModifier", 10),
            pt.get<std::string>("global.sObjectPrefix", "GRS_"),
            pt.get<bool>("global.bLawnmower", true),
            pt.get<bool>("global.bLawnmowerDeepClean", false),
            pt.get<bool>("global.bLawnmowerPatches", true),
            pt.get<float>("global.fLawnmowerPatchPadding", 128.0f),
            pt.get<bool>("global.bLawnmowerIgnoreOrganicPlants", false),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerTreeRadius").value_or(120.0f),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerTreePatchPadding"),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerSmallFloraRadius"),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerSmallFloraPatchPadding"),
            pt.get<bool>("global.bLawnmowerScaleDownVegetation", false),
            pt.get<bool>("global.bLawnmowerMeshClearance", false),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerGeneratedFootprint").value_or(10.0f),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerPatchFootprint").value_or(14.0f),
            pt.get<std::string>("global.sLawnmowerOpenMWConfig", ""),
            pt.get<bool>("global.bLawnmowerArchitectureClearance", false),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerArchitecturePatchPadding").value_or(0.0f),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerLegacyObjectPatchPadding"),
            pt.get<bool>("global.bLawnmowerStaticFootprint", false),
            getNonnegativeFiniteGlobalFloat(pt, "fLawnmowerStaticFootprintPadding").value_or(12.0f)
    );
}

template<class T>
std::ostream& operator<<(std::ostream& os, const std::optional<T>& value) {
    if (value.has_value()) {
        os << value.value();
    } else {
        os << "[optional empty]";
    }
    return os;
}

std::ostream& operator<<(std::ostream& os, const Bounds& bounds) {
    os << "{Bounds min: " << bounds.min << " max: " << bounds.max << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const PatchPlacementGroup& patch) {
    os << "{PatchPlacementGroup name: " << patch.name
       << " cellSize: " << patch.cellSize
       << " gap: " << patch.gap
       << " sparseTileChance: " << patch.sparseTileChance
       << " chance: " << patch.chance
       << " radius: " << patch.radius
       << " noise: " << patch.noise
       << " suppressBase: " << patch.suppressBase
       << " placements: " << patch.placements.size() << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const PlacementExclusions& exclusions) {
    if (exclusions.distanceFromTexture.has_value()) {
        os << "{PlacementExclusions texture: " << exclusions.texture << " distanceFromTexture: "
           << exclusions.distanceFromTexture.value() << "}";
    } else {
        os << "{PlacementExclusions texture: " << exclusions.texture << " distanceFromTexture: "
           << "{optional empty}" << "}";
    }
    return os;
}

std::ostream& operator<<(std::ostream& os, const ObjectPlacementPossibility& possibility) {
    os << "{ObjectPlacementPossibility idOrMesh: ";
    if (std::holds_alternative<ObjectId>(possibility.idOrMesh)) {
        os << std::get<ObjectId>(possibility.idOrMesh);
    } else {
        os << std::get<Mesh>(possibility.idOrMesh);
    }

    os << " alignToNormal: " << possibility.alignToNormal
       << " heights: " << possibility.heights
       << " positionRandomization: " << possibility.positionRandomization
       << " scaleRandomization: " << possibility.scaleRandomization
       << " minimumAngle: " << possibility.minimumAngle.asDegrees()
       << " maximumAngle: " << possibility.maximumAngle.asDegrees()
       << " solidClearance: " << possibility.solidClearance;

    os << " chance: " << possibility.chance << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const Behaviour& behaviour) {
    os << "{Behaviour placeMeshesBehaviour: " << behaviour.placeMeshesBehaviour << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const std::vector<ObjectPlacementPossibility>& possibilities) {
    os << "[";
    for (const auto& item: possibilities) {
        os << item << ", ";
    }
    os << "]";
    return os;
}

std::ostream& operator<<(std::ostream& os, const std::vector<PatchPlacementGroup>& patches) {
    os << "[";
    for (const auto& item: patches) {
        os << item << ", ";
    }
    os << "]";
    return os;
}

std::ostream& operator<<(std::ostream& os, const std::vector<PlacementExclusions>& exclusions) {
    os << "[";
    for (const auto& item: exclusions) {
        os << item << ", ";
    }
    os << "]";
    return os;
}

std::ostream& operator<<(std::ostream& os, const std::map<Selector, Behaviour>& behaviours) {
    os << "{";
    for (const auto& item: behaviours) {
        os << item.first << " = " << item.second << ", ";
    }
    os << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const PlaceMeshesBehaviour& behaviour) {
    os << "{PlaceMeshesBehaviour clump: " << behaviour.clump << " gap: " << behaviour.gap
       << " sparseTileChance: " << behaviour.sparseTileChance
       << " zOffset: " << behaviour.zOffset
       << " placements: " << behaviour.placements
       << " exclusions: " << behaviour.exclusions
       << " patches: " << behaviour.patches
       << " textureEdgeFadeDistance: " << behaviour.textureEdgeFadeDistance
       << " textureEdgeFadeMinChance: " << behaviour.textureEdgeFadeMinChance
       << " blendNeighborTextures: " << behaviour.blendNeighborTextures
       << " blendNeighborRadius: " << behaviour.blendNeighborRadius
       << " blendNeighborChanceMax: " << behaviour.blendNeighborChanceMax
       << " blendNeighborAllow: " << behaviour.blendNeighborAllow.size() << "}";
    return os;
}

std::ostream& operator<<(std::ostream& os, const Configuration& configuration) {
    os << "{Configuration behaviours: " << configuration.behaviours
       << " globalZOffset: " << configuration.globalZOffset
       << " objectPrefix: " << configuration.objectPrefix
       << " lawnmowerEnabled: " << configuration.lawnmowerEnabled
       << " lawnmowerDeepClean: " << configuration.lawnmowerDeepClean
       << " lawnmowerPatches: " << configuration.lawnmowerPatches
       << " lawnmowerPatchPadding: " << configuration.lawnmowerPatchPadding
       << " lawnmowerIgnoreOrganicPlants: " << configuration.lawnmowerIgnoreOrganicPlants
       << " lawnmowerTreeRadius: " << configuration.lawnmowerTreeRadius
       << " lawnmowerTreePatchPadding: " << configuration.lawnmowerTreePatchPadding
       << " lawnmowerSmallFloraRadius: " << configuration.lawnmowerSmallFloraRadius
       << " lawnmowerSmallFloraPatchPadding: " << configuration.lawnmowerSmallFloraPatchPadding
       << " lawnmowerScaleDownVegetation: " << configuration.lawnmowerScaleDownVegetation
       << " lawnmowerMeshClearance: " << configuration.lawnmowerMeshClearance
       << " lawnmowerGeneratedFootprint: " << configuration.lawnmowerGeneratedFootprint
       << " lawnmowerPatchFootprint: " << configuration.lawnmowerPatchFootprint
       << " lawnmowerOpenMwConfig: " << configuration.lawnmowerOpenMwConfig
       << " lawnmowerArchitectureClearance: " << configuration.lawnmowerArchitectureClearance
       << " lawnmowerArchitecturePatchPadding: " << configuration.lawnmowerArchitecturePatchPadding
       << " lawnmowerStaticFootprint: " << configuration.lawnmowerStaticFootprint
       << " lawnmowerStaticFootprintPadding: " << configuration.lawnmowerStaticFootprintPadding << "}";
    return os;
}
