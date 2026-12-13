// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "Configuration.h"
#include "Lawnmower.h"
#include "SolidGeometry.h"

// Only immutable base-object work belongs here. Position, rotation, reference
// scale, transformed bounds, fallback counters and warning order stay in the
// reference loop. Model-path pointers belong to the fully loaded metadata
// indexes; neither those indexes nor configuration may change during a cache's
// lifetime. Generator creates a new cache for every doGenerate invocation.
struct BlockerBaseProperties {
    enum class Disposition { Skipped, OrganicPlant, Blocker };
    Disposition disposition = Disposition::Skipped;
    float radius = 0.0f;
    float patchPadding = 0.0f;
    bool smallFlora = false;
    bool footprint = false;
    bool scaleDownVegetation = false;
    bool geometryCandidate = false;
    bool genericExplicit = false;
    ArchitectureClearance architecture = ArchitectureClearance::None;
    const std::string* modelPath = nullptr;
    std::shared_ptr<const SolidModel> model;
};

template<class StaticPath, class DoorPath, class Container, class Model>
BlockerBaseProperties resolveBlockerBase(const Configuration& configuration, bool solidModels,
        const std::string& id, StaticPath staticPathFor, DoorPath doorPathFor,
        Container containerFor, Model modelFor) {
    BlockerBaseProperties result;
    auto radius = getLawnmowerRadiusForRefId(id);
    const bool rock = isLawnmowerRockRefId(id);
    const auto* staticPath = solidModels ? staticPathFor(id) : nullptr;
    result.footprint = configuration.lawnmowerStaticFootprint && staticPath
        && isLawnmowerFootprintStatic(id, *staticPath);
    if (!radius && staticPath && (rock || result.footprint)) radius = 400.0f;
    if (!radius) return result;
    if (configuration.lawnmowerIgnoreOrganicPlants && shouldIgnoreOrganicPlant(id, containerFor(id))) {
        result.disposition = BlockerBaseProperties::Disposition::OrganicPlant;
        return result;
    }
    result.disposition = BlockerBaseProperties::Disposition::Blocker;
    const bool tree = isLawnmowerTreeRefId(id);
    result.smallFlora = isLawnmowerSmallFloraRefId(id);
    result.radius = tree ? configuration.lawnmowerTreeRadius : radius.value();
    result.patchPadding = tree ? configuration.lawnmowerTreePatchPadding : configuration.lawnmowerPatchPadding;
    if (!tree && !isExplicitNoGrassRefId(id))
        result.patchPadding = configuration.lawnmowerLegacyObjectPatchPadding.value_or(result.patchPadding);
    if (result.smallFlora) {
        result.radius = configuration.lawnmowerSmallFloraRadius.value_or(result.radius);
        result.patchPadding = configuration.lawnmowerSmallFloraPatchPadding.value_or(result.patchPadding);
    }
    result.scaleDownVegetation = configuration.lawnmowerScaleDownVegetation && isLawnmowerVegetationRefId(id);
    result.modelPath = staticPath;
    if (solidModels && configuration.lawnmowerArchitectureClearance && !tree && !rock && !result.smallFlora && !result.footprint) {
        const auto* doorPath = result.modelPath ? nullptr : doorPathFor(id);
        if (doorPath) result.modelPath = doorPath;
        result.architecture = getArchitectureClearance(id,
            result.modelPath ? *result.modelPath : std::string(), doorPath != nullptr);
    }
    result.genericExplicit = solidModels && configuration.lawnmowerArchitectureClearance
        && !result.footprint && result.architecture == ArchitectureClearance::None && result.modelPath
        && canUseGenericExplicitClearance(id, *result.modelPath);
    if (result.genericExplicit) result.architecture = ArchitectureClearance::Surface;
    result.geometryCandidate = solidModels
        && (tree || rock || result.footprint || result.architecture != ArchitectureClearance::None) && !result.smallFlora;
    if (result.geometryCandidate) {
        const bool allowVisual = result.footprint || (result.architecture != ArchitectureClearance::None && !result.genericExplicit);
        auto model = result.modelPath ? modelFor(*result.modelPath, allowVisual, result.footprint) : nullptr;
        // Preserve the existing explicit-only fallback when combined footprint
        // geometry cannot be parsed. Each parser mode remains a separate lookup.
        if (result.footprint && !model) model = modelFor(*result.modelPath, false, false);
        if (model && (model->hasExplicitCollision || (allowVisual && model->usesVisualFallback))
            && !model->collisionTriangles.empty() && model->collisionBounds.valid) result.model = std::move(model);
    }
    return result;
}

class BlockerBaseCache {
public:
    static constexpr std::size_t MaxEntries = 65536;
    static constexpr std::size_t MaxKeyBytes = 8u * 1024u * 1024u;
    static constexpr std::size_t MaxSingleKeyBytes = 4096;
    struct Stats { std::size_t hits = 0, misses = 0, uncached = 0; };

    explicit BlockerBaseCache(std::size_t entries = MaxEntries, std::size_t bytes = MaxKeyBytes,
                              std::size_t singleKeyBytes = MaxSingleKeyBytes)
        : entryLimit(std::min(entries, MaxEntries)), byteLimit(std::min(bytes, MaxKeyBytes)),
          singleKeyLimit(std::min(singleKeyBytes, MaxSingleKeyBytes)) {}

    template<class Resolve>
    const BlockerBaseProperties& get(const std::string& id, Resolve resolve) {
        const auto found = entries.find(id);
        if (found != entries.end()) { ++stats.hits; return found->second; }
        ++stats.misses;
        if (entries.size() >= entryLimit || id.size() > singleKeyLimit || id.size() > byteLimit - keyBytes) {
            ++stats.uncached;
            uncached.emplace(resolve(id));
            return *uncached;
        }
        auto result = resolve(id);
        const auto inserted = entries.emplace(id, std::move(result)).first;
        keyBytes += id.size();
        return inserted->second;
    }
    std::size_t size() const { return entries.size(); }
    std::size_t storedKeyBytes() const { return keyBytes; }
    const Stats& statistics() const { return stats; }

private:
    // Exact strings deliberately preserve case, embedded bytes and historical
    // classifier behavior. Negative decisions are cached too. Never evict:
    // after a limit is reached only new IDs use the uncached scratch result.
    // The returned reference must be consumed before the next get() call.
    const std::size_t entryLimit, byteLimit, singleKeyLimit;
    std::unordered_map<std::string, BlockerBaseProperties> entries;
    std::optional<BlockerBaseProperties> uncached;
    std::size_t keyBytes = 0;
    Stats stats;
};
