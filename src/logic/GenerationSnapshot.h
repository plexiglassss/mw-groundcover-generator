#pragma once

#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <vector>
#include <boost/random/mersenne_twister.hpp>
#include "xxhash.h"
#include "SolidGeometry.h"
#include "Configuration.h"
#if __has_include("GenerationCacheVersion.h")
#include "GenerationCacheVersion.h"
#else
// Ad-hoc non-CMake builds retain a conservative per-build fallback.
#define MWGC_GENERATION_BUILD_SIGNATURE "unconfigured " __DATE__ " " __TIME__
#endif
#include "esp/ESFileContainer.h"

namespace generation_snapshot {
using Bytes = std::vector<std::uint8_t>;

class Writer {
public:
    Bytes bytes;
    void u32(std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    void u64(std::uint64_t value) { u32(static_cast<std::uint32_t>(value)); u32(static_cast<std::uint32_t>(value >> 32)); }
    void real(float value) { u32(std::bit_cast<std::uint32_t>(value)); }
    void real(double value) { u64(std::bit_cast<std::uint64_t>(value)); }
    void text(const std::string& value) {
        if (value.size() > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("Cache string too large");
        u32(static_cast<std::uint32_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void vector(Vector3 value) { real(value.x); real(value.y); real(value.z); }
    void bounds(const SolidBounds& value) { u32(value.valid); vector(value.min); vector(value.max); }
    void digest(std::span<const std::uint8_t> data) {
        const auto hash = XXH3_128bits(data.data(), data.size());
        u64(data.size()); u64(hash.low64); u64(hash.high64);
    }
};

class Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset = 0;
public:
    explicit Reader(std::span<const std::uint8_t> input) : bytes(input) {}
    std::uint32_t u32() {
        if (bytes.size() - offset < 4) throw std::runtime_error("Truncated cell cache");
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(bytes[offset++]) << (8 * i);
        return value;
    }
    float real() { return std::bit_cast<float>(u32()); }
    std::string text(std::size_t maximum = 1024 * 1024) {
        const auto count = u32();
        if (count > maximum || count > bytes.size() - offset) throw std::runtime_error("Invalid cell cache string");
        std::string value(reinterpret_cast<const char*>(bytes.data() + offset), count);
        offset += count; return value;
    }
    Vector3 vector() { const auto x = real(), y = real(), z = real(); return {x,y,z}; }
    bool atEnd() const { return offset == bytes.size(); }
    std::size_t remaining() const { return bytes.size() - offset; }
};

inline std::string rngText(const boost::mt19937& rng) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << rng;
    return stream.str();
}
inline boost::mt19937 readRng(const std::string& value) {
    // Boost consumes std::ws after the final state word. Supply a separator
    // so extracting that final integer does not set eofbit before its ws sentry.
    std::istringstream stream(value + " ");
    stream.imbue(std::locale::classic());
    boost::mt19937 rng;
    if (!(stream >> rng)) throw std::runtime_error("Invalid cell cache random state");
    if (!stream.eof()) stream >> std::ws;
    if (!stream.eof()) throw std::runtime_error("Trailing cell cache random state");
    return rng;
}

inline Bytes configurationIdentity(const Configuration& cfg) {
    Writer out;
    // CMake binds the implementation sources, dependency manifest, compiler
    // version and build flags. A changed implementation cannot reuse old chunks.
    out.text("MWGC-0.6.16-cell-v1");
    out.text(MWGC_GENERATION_BUILD_SIGNATURE);
#ifdef NDEBUG
    out.u32(1);
#else
    out.u32(0);
#endif
    out.real(cfg.globalZOffset); out.text(cfg.objectPrefix);
    out.u32(cfg.lawnmowerEnabled); out.u32(cfg.lawnmowerDeepClean); out.u32(cfg.lawnmowerPatches);
    out.real(cfg.lawnmowerPatchPadding); out.u32(cfg.lawnmowerIgnoreOrganicPlants);
    out.real(cfg.lawnmowerTreeRadius); out.real(cfg.lawnmowerTreePatchPadding);
    const auto optionalReal = [&](const std::optional<float>& value) { out.u32(value.has_value()); if (value) out.real(*value); };
    optionalReal(cfg.lawnmowerSmallFloraRadius); optionalReal(cfg.lawnmowerSmallFloraPatchPadding);
    out.u32(cfg.lawnmowerScaleDownVegetation); out.u32(cfg.lawnmowerMeshClearance);
    out.real(cfg.lawnmowerGeneratedFootprint); out.real(cfg.lawnmowerPatchFootprint);
    const auto configPath = cfg.lawnmowerOpenMwConfig.u8string(); out.text(std::string(configPath.begin(), configPath.end()));
    out.u32(cfg.lawnmowerArchitectureClearance); out.real(cfg.lawnmowerArchitecturePatchPadding);
    optionalReal(cfg.lawnmowerLegacyObjectPatchPadding);
    out.u32(cfg.lawnmowerStaticFootprint); out.real(cfg.lawnmowerStaticFootprintPadding);
    const auto choices = [&](const std::vector<ObjectPlacementPossibility>& values) {
        out.u64(values.size());
        for (const auto& value : values) {
            const bool id = std::holds_alternative<ObjectId>(value.idOrMesh); out.u32(id);
            out.text(id ? std::get<ObjectId>(value.idOrMesh).get() : std::get<Mesh>(value.idOrMesh).get());
            out.real(value.chance); out.u32(value.alignToNormal);
            out.real(value.heights.min); out.real(value.heights.max);
            out.real(value.positionRandomization.min); out.real(value.positionRandomization.max);
            out.real(value.scaleRandomization.min); out.real(value.scaleRandomization.max);
            out.real(value.minimumAngle.asRadians()); out.real(value.maximumAngle.asRadians()); out.real(value.solidClearance);
        }
    };
    out.u64(std::distance(cfg.begin(), cfg.end()));
    for (const auto& [selector, behaviour] : cfg) {
        out.text(selector.texture); out.u32(selector.selector.has_value()); if (selector.selector) out.text(*selector.selector);
        out.u32(behaviour.placeMeshesBehaviour.has_value()); if (!behaviour.placeMeshesBehaviour) continue;
        const auto& value = *behaviour.placeMeshesBehaviour;
        out.u32(value.clump); out.u32(value.gap); out.real(value.sparseTileChance); optionalReal(value.zOffset);
        choices(value.placements); out.u64(value.exclusions.size());
        for (const auto& exclusion : value.exclusions) {
            out.text(exclusion.texture); out.u32(exclusion.distanceFromTexture.has_value());
            if (exclusion.distanceFromTexture) out.u32(*exclusion.distanceFromTexture);
        }
        out.u64(value.patches.size());
        for (const auto& patch : value.patches) {
            out.text(patch.name); out.u32(patch.cellSize); out.u32(patch.gap);
            out.real(patch.sparseTileChance); out.real(patch.chance); out.real(patch.radius.min); out.real(patch.radius.max);
            out.real(patch.noise); out.u32(patch.suppressBase); choices(patch.placements);
        }
        out.real(value.textureEdgeFadeDistance); out.real(value.textureEdgeFadeMinChance);
        out.u32(value.blendNeighborTextures); out.real(value.blendNeighborRadius); out.real(value.blendNeighborChanceMax);
        out.u64(value.blendNeighborAllow.size()); for (const auto& allowed : value.blendNeighborAllow) out.text(allowed);
    }
    Writer digest; digest.digest(out.bytes); return digest.bytes;
}

// Fingerprint exactly the parsed fields used by placement and clearance.
// No addresses, filesystem timestamps, or BVH node layouts enter this key.
inline Bytes modelIdentity(const SolidModel* model) {
    Writer out; out.u32(model != nullptr);
    if (!model) return out.bytes;
    out.bounds(model->collisionBounds); out.bounds(model->visualBounds);
    out.u32(model->hasExplicitCollision); out.u32(model->usesVisualFallback);
    out.u32(model->includesVisualSurface); out.u32(model->visualBoundsReliable);
    out.u64(model->collisionTriangles.size());
    for (const auto& triangle : model->collisionTriangles) {
        out.vector(triangle.a); out.vector(triangle.b); out.vector(triangle.c);
    }
    out.u64(model->collisionParts.size());
    for (const auto& part : model->collisionParts) {
        out.bounds(part.bounds); out.u64(part.firstTriangle); out.u64(part.triangleCount);
    }
    Writer digest; digest.digest(out.bytes); return digest.bytes;
}

inline Bytes terrainIdentity(ESFileContainer& fc, const GridId& grid) {
    Writer out; out.u32(static_cast<std::uint32_t>(grid.x)); out.u32(static_cast<std::uint32_t>(grid.y));
    const auto land = fc.getLand(grid.x, grid.y);
    out.u32(land != nullptr);
    if (!land) return out.bytes;
    const auto& heights = land->getHeightData();
    out.u32(heights.has_value());
    if (heights) {
        out.u64(heights->num_elements());
        for (std::size_t i = 0; i < heights->num_elements(); ++i) out.u32(static_cast<std::uint32_t>(heights->data()[i]));
    }
    const auto& textures = land->getLandTextures();
    out.u32(textures.has_value());
    const auto file = fc.getLandFile(grid.x, grid.y);
    if (textures) {
        out.u64(textures->num_elements());
        std::map<std::uint16_t, bool> palette;
        for (std::size_t i = 0; i < textures->num_elements(); ++i) {
            const auto index = textures->data()[i]; out.u32(index); palette.emplace(index, true);
        }
        // LAND palettes belong to their supplying plugin, not a global LTEX map.
        for (const auto& [index, unused] : palette) {
            const bool present = index != 0 && file && file->getLTexExists(index - 1);
            out.u32(index); out.u32(present);
            if (present) { const auto texture = file->getLTex(index - 1); out.text(texture->getID()); out.text(texture->getPath()); }
        }
    }
    Writer digest; digest.digest(out.bytes); return digest.bytes;
}
} // namespace generation_snapshot
