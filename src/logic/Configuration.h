#ifndef MW_MESH_GEN_CONFIGURATION_H
#define MW_MESH_GEN_CONFIGURATION_H

#include <string>
#include <optional>
#include <vector>
#include <map>
#include <filesystem>
#include <variant>
#include <ostream>

#include "spdlog/spdlog.h"

#include "math/Angle.h"

class ObjectId {
    const std::string value;
public:
    ObjectId(const std::string& v) : value(v) {}
    const std::string& get() const { return value; }

    friend std::ostream& operator<<(std::ostream& os, const ObjectId& id) {
        os << "{ObjectId id:" << id.value << "}";
        return os;
    }
};


class Mesh {
    const std::string value;
public:
    Mesh(const std::string& v) : value(v) {}
    const std::string& get() const { return value; }

    friend std::ostream& operator<<(std::ostream& os, const Mesh& mesh) {
        os << "{Mesh value: " << mesh.value << "}";
        return os;
    }
};

struct Bounds {
    friend std::ostream& operator<<(std::ostream& os, const Bounds& bounds);

    const float min;
    const float max;
};

struct PlacementExclusions {
    friend std::ostream& operator<<(std::ostream& os, const PlacementExclusions& exclusions);

    const std::string texture;
    const std::optional<int> distanceFromTexture;
};
struct ObjectPlacementPossibility {
    friend std::ostream& operator<<(std::ostream& os, const ObjectPlacementPossibility& possibility);

    const std::variant<ObjectId, Mesh> idOrMesh;
    const float chance;

    const bool alignToNormal;
    const Bounds heights;
    const Bounds positionRandomization;
    const Bounds scaleRandomization;
    const Angle minimumAngle;
    const Angle maximumAngle;
    // Additional horizontal clearance from solid objects, in unscaled mesh
    // units. Ordinary grass keeps its existing density when this is omitted.
    const float solidClearance = 0.0f;
};


struct PatchPlacementGroup {
    friend std::ostream& operator<<(std::ostream& os, const PatchPlacementGroup& patch);

    const std::string name;
    const int cellSize;
    const int gap;
    const float sparseTileChance;
    const float chance;
    const Bounds radius;
    const float noise;
    const bool suppressBase;
    const std::vector<ObjectPlacementPossibility> placements;
};

class Selector {
public:
    const std::string texture;
    const std::optional<std::string> selector;

    Selector(const std::string& tex) : texture(tex) {};
    Selector(const std::string& tex, const std::string& sel) : texture(tex), selector(sel) {};

    bool operator< (const Selector& rhs) const {
        return std::tie(texture, selector) < std::tie(rhs.texture, rhs.selector);
    }

    std::string toLegacyCategory() const {
        if (selector.has_value()) {
            return texture + ":" + selector.value();
        } else {
            return texture;
        }
    }

    bool operator==(const Selector& rhs) const {
        return texture == rhs.texture &&
               selector == rhs.selector;
    }

    bool operator!=(const Selector& rhs) const {
        return !(rhs == *this);
    }

    friend std::ostream& operator<<(std::ostream& os, const Selector& aSelector) {
        os << "{Selector " << aSelector.toLegacyCategory() << "}";
        return os;
    }
};


struct PlaceMeshesBehaviour {
    friend std::ostream& operator<<(std::ostream& os, const PlaceMeshesBehaviour& behaviour);

    const bool clump;
    const int gap;
    const float sparseTileChance;
    const std::optional<float> zOffset;

    const std::vector<ObjectPlacementPossibility> placements;
    const std::vector<PlacementExclusions> exclusions;
    const std::vector<PatchPlacementGroup> patches;

    // Optional stochastic feathering near LAND texture borders.
    // This helps avoid harsh/angular grass-to-road or grass-to-dirt edges.
    const float textureEdgeFadeDistance;
    const float textureEdgeFadeMinChance;

    // Optional border-aware mesh-pool blending. When bBlendNeighborTextures=1,
    // base grass near a neighbouring LAND texture can choose from that
    // neighbour's configured mesh pool instead of creating a hard visual seam.
    // fBlendNeighborRadius, fBlendNeighborChanceMax, and sBlendNeighborAllowX
    // are optional; existing sBan rules from both sections are respected.
    const bool blendNeighborTextures;
    const float blendNeighborRadius;
    const float blendNeighborChanceMax;
    const std::vector<std::string> blendNeighborAllow;
};


struct Behaviour {
    friend std::ostream& operator<<(std::ostream& os, const Behaviour& behaviour);

    const std::optional<PlaceMeshesBehaviour> placeMeshesBehaviour;
};

class Configuration {
    const std::map<Selector, Behaviour> behaviours;
public:
    const float globalZOffset;
    const std::string objectPrefix;
    const bool lawnmowerEnabled;
    const bool lawnmowerDeepClean;
    const bool lawnmowerPatches;
    const float lawnmowerPatchPadding;
    const bool lawnmowerIgnoreOrganicPlants;
    const float lawnmowerTreeRadius;
    const float lawnmowerTreePatchPadding;
    const std::optional<float> lawnmowerSmallFloraRadius;
    const std::optional<float> lawnmowerSmallFloraPatchPadding;
    const bool lawnmowerScaleDownVegetation;
    const bool lawnmowerMeshClearance;
    const float lawnmowerGeneratedFootprint;
    const float lawnmowerPatchFootprint;
    const std::filesystem::path lawnmowerOpenMwConfig;
    const bool lawnmowerArchitectureClearance;
    const float lawnmowerArchitecturePatchPadding;
    const std::optional<float> lawnmowerLegacyObjectPatchPadding;
    const bool lawnmowerStaticFootprint;
    const float lawnmowerStaticFootprintPadding;

    std::optional<std::reference_wrapper<const Behaviour>> get(const Selector& selector) const {
        auto result = behaviours.find(selector);
        if (result == behaviours.end()) {
            return std::nullopt;
        }
        return result->second;
    }

    std::map<Selector, Behaviour>::const_iterator begin() const {
        return behaviours.begin();
    }

    std::map<Selector, Behaviour>::const_iterator end() const {
        return behaviours.end();
    }

    Configuration(const std::map<Selector, Behaviour>& map, int offset, const std::string& prefix,
        bool lawnmowerEnabled, bool lawnmowerDeepClean, bool lawnmowerPatches,
        float lawnmowerPatchPadding, bool lawnmowerIgnoreOrganicPlants = false,
        float lawnmowerTreeRadius = 120.0f, std::optional<float> lawnmowerTreePatchPadding = std::nullopt,
        std::optional<float> lawnmowerSmallFloraRadius = std::nullopt,
        std::optional<float> lawnmowerSmallFloraPatchPadding = std::nullopt,
        bool lawnmowerScaleDownVegetation = false,
        bool lawnmowerMeshClearance = false,
        float lawnmowerGeneratedFootprint = 10.0f, float lawnmowerPatchFootprint = 14.0f,
        const std::filesystem::path& lawnmowerOpenMwConfig = {},
        bool lawnmowerArchitectureClearance = false,
        float lawnmowerArchitecturePatchPadding = 0.0f,
        std::optional<float> lawnmowerLegacyObjectPatchPadding = std::nullopt,
        bool lawnmowerStaticFootprint = false, float lawnmowerStaticFootprintPadding = 12.0f)
        : behaviours(map), globalZOffset(offset), objectPrefix(prefix), lawnmowerEnabled(lawnmowerEnabled),
          lawnmowerDeepClean(lawnmowerDeepClean), lawnmowerPatches(lawnmowerPatches),
          lawnmowerPatchPadding(lawnmowerPatchPadding), lawnmowerIgnoreOrganicPlants(lawnmowerIgnoreOrganicPlants),
          lawnmowerTreeRadius(lawnmowerTreeRadius),
          lawnmowerTreePatchPadding(lawnmowerTreePatchPadding.value_or(lawnmowerPatchPadding)),
          lawnmowerSmallFloraRadius(lawnmowerSmallFloraRadius),
          lawnmowerSmallFloraPatchPadding(lawnmowerSmallFloraPatchPadding),
          lawnmowerScaleDownVegetation(lawnmowerScaleDownVegetation),
          lawnmowerMeshClearance(lawnmowerMeshClearance),
          lawnmowerGeneratedFootprint(lawnmowerGeneratedFootprint),
          lawnmowerPatchFootprint(lawnmowerPatchFootprint),
          lawnmowerOpenMwConfig(lawnmowerOpenMwConfig),
          lawnmowerArchitectureClearance(lawnmowerArchitectureClearance),
          lawnmowerArchitecturePatchPadding(lawnmowerArchitecturePatchPadding),
          lawnmowerLegacyObjectPatchPadding(lawnmowerLegacyObjectPatchPadding),
          lawnmowerStaticFootprint(lawnmowerStaticFootprint),
          lawnmowerStaticFootprintPadding(lawnmowerStaticFootprintPadding) {}

    friend std::ostream& operator<<(std::ostream& os, const Configuration& configuration);
};


Configuration loadConfigurationFromIni(const std::shared_ptr<spdlog::logger> logger, const std::filesystem::path& path);

#endif //MW_MESH_GEN_CONFIGURATION_H
