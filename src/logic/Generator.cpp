#include "logic/WriteControl.h"
#include "Generator.h"

#include <cassert>
#include <stdexcept>
#include <cmath>
#include <algorithm>
#include <tuple>
#include <array>
#include <cctype>
#include <limits>

#include <boost/random/uniform_real.hpp>
#include <boost/random/discrete_distribution.hpp>
#include <boost/algorithm/string/case_conv.hpp>

#include "xxhash.h"

#include "esp/ESFileContainer.h"
#include "esp/MutableEsp.h"

#include "Configuration.h"
#include "FixPosition.h"
#include "Lawnmower.h"
#include "SolidAssets.h"
#include "SolidGeometry.h"
#include "ParallelWork.h"
#include "GenerationCache.h"
#include "GenerationSnapshot.h"
#include "GameConfiguration.h"
#include "WorldInputs.h"
#include "PlacementModels.h"
#include "BlockerBaseCache.h"

#include "math/Util.h"

template <typename T>
class Lazy {
private:
    std::function<T()> initializer;
    std::unique_ptr<T> instance;
public:
    Lazy(std::function<T()> initializer) : initializer(std::move(initializer)) {}

    T& get() {
        if (instance == nullptr) {
            instance = std::make_unique<T>(initializer());
        }
        return *instance;
    }
};

std::string toBase36(uint64_t value) {
    const char* digits = "0123456789abcdefghijklmnopqrstuvwxyz";
    std::string result;

    if (value == 0) return "0";

    while (value > 0) {
        result = digits[value % 36] + result;
        value /= 36;
    }

    return result;
}

std::string toMeshId(std::map<std::string, std::string>& cache, const std::string& prefix, const std::string& value) {
    // This is not really for performance, but rather correctness. We can use this to ensure that we don't get a
    // collision
    if (cache.contains(value)) {
        return cache[value];
    }

    // 128 bit hash would be better, but there isn't a cross platform 128 bit type
    uint64_t hash = XXH3_64bits(value.data(), value.size());
    std::string hashBase36 = toBase36(hash);
    for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->second == hashBase36) {
            throw std::runtime_error("Found conflicting hash " + hashBase36 + " . One of the input was: " + value +
                                     " and the other was " + it->first);
        }
    }
    cache[value] = prefix + hashBase36;
    return cache[value];
}


struct LawnmowerBlocker {
    float x;
    float y;
    float radius;
    float patchPadding;
    std::string name;
    bool smallFlora = false;
    bool staticFootprint = false;
    float footprintPadding = 0.0f;
    ArchitectureClearance architecture = ArchitectureClearance::None;
    std::shared_ptr<const SolidModel> model;
    SolidTransform transform;
    SolidBounds worldBounds;
    PreparedSolidReference prepared;
    SolidBounds influenceBounds;
    SolidBounds bucketBounds;
};

static bool finiteReferencePosition(const ESCellReference& ref) {
    return std::isfinite(ref.position.x) && std::isfinite(ref.position.y) && std::isfinite(ref.position.z);
}

static SolidBounds expandHorizontalBounds(SolidBounds bounds, float margin) {
    bounds.min.x -= margin;
    bounds.min.y -= margin;
    bounds.max.x += margin;
    bounds.max.y += margin;
    return bounds;
}

static SolidBounds clearanceBucketBounds(const LawnmowerBlocker& blocker, float rootReach, float margin) {
    auto bounds = blocker.model ? expandHorizontalBounds(blocker.worldBounds, rootReach + margin)
                                : blocker.influenceBounds;
    const float reach = blocker.model ? rootReach : blocker.radius;
    const auto source = blocker.model ? blocker.worldBounds
        : SolidBounds{{blocker.x, blocker.y, 0}, {blocker.x, blocker.y, 0}, true};
    const auto padAxis = [&](float& low, float& high, float sourceLow, float sourceHigh, float reference) {
        // Existing uncertain bounds are deliberately kept uncertain so that
        // the shortlist includes them and the original narrow phase decides.
        if (!std::isfinite(low) || !std::isfinite(high) || low > high) return;
        // SolidGeometry's bounds/SAT checks admit 1e-6 of surface contact.
        // A single nextafter near zero is much smaller and could prune that
        // contact. Also cover float addition/subtraction error using the
        // ORIGINAL magnitudes: an expanded endpoint may have cancelled to
        // zero and no longer reveals the precision of its operands.
        constexpr double overlapTolerance = 1e-6;
        const double magnitude = std::max({1.0, std::abs(static_cast<double>(sourceLow)),
            std::abs(static_cast<double>(sourceHigh)), std::abs(static_cast<double>(reference))})
            + std::abs(static_cast<double>(reach)) + std::abs(static_cast<double>(margin));
        const double padding = overlapTolerance + 8.0 * std::numeric_limits<float>::epsilon() * magnitude;
        const float infinity = std::numeric_limits<float>::infinity();
        if (!std::isfinite(padding)) {
            low = -infinity; high = infinity;
            return;
        }
        const auto outward = [&](double value, bool lower) {
            // Guard the conversion itself at extreme finite inputs. Infinity
            // makes this optional index conservative; it is never passed to
            // the unchanged collision tests as a placement envelope.
            constexpr double limit = std::numeric_limits<float>::max();
            if (value < -limit) return -infinity;
            if (value > limit) return infinity;
            return std::nextafter(static_cast<float>(value), lower ? -infinity : infinity);
        };
        low = outward(static_cast<double>(low) - padding, true);
        high = outward(static_cast<double>(high) + padding, false);
    };
    padAxis(bounds.min.x, bounds.max.x, source.min.x, source.max.x, blocker.x);
    padAxis(bounds.min.y, bounds.max.y, source.min.y, source.max.y, blocker.y);
    return bounds;
}

static float maximumRotatedReach(const SolidBounds& bounds, float scale) {
    // A sphere around the model origin contains every possible generated
    // rotation, including terrain alignment and offset mesh geometry.
    const double x = std::max(std::abs(bounds.min.x), std::abs(bounds.max.x));
    const double y = std::max(std::abs(bounds.min.y), std::abs(bounds.max.y));
    const double z = std::max(std::abs(bounds.min.z), std::abs(bounds.max.z));
    return static_cast<float>(std::sqrt(x * x + y * y + z * z) * scale);
}

struct ObjectInstance {
    const ObjectId objectId;
    const Vector3 position;
    const Vector3 rotation;
    const float scale;
};

void Generator::logCellStart(const GridId& grid, const ESFileRef& landRecordFile, const std::optional<std::string>& cellName, const std::optional<std::string>& cellRegion) {
    auto fileName = landRecordFile->getFilePath().filename().string();
    if (cellName.has_value() && cellRegion.has_value()) {
        logger->info(R"(Processing cell {}, cell name="{}, region="{}", using LAND record from="{}")", grid, cellName.value(), cellRegion.value(), fileName);
    } else if (cellName.has_value()) {
        logger->info(R"(Processing cell {}, cell name="{}", using LAND record from="{}")", grid, cellName.value(), fileName);
    } else if (cellRegion.has_value()) {
        logger->info(R"(Processing cell {}, region="{}", using LAND record from="{}")", grid, cellRegion.value(), fileName);
    } else {
        logger->info("Processing cell {}, using LAND record from=\"{}\"", grid, fileName);
    }
}


void Generator::logCellInformation(const std::vector<CellTextureLog>& cellTextureLogs) {
    logger->info("Saw the following textures and applied rules:");
    std::set<CellTextureLog> seen;
    for (const auto& item: cellTextureLogs) {
        if (seen.find(item) != seen.end()) {
            continue;
        }
        seen.insert(item);

        std::string selectorStr = "none (no rule found)";
        if (item.selector.has_value()) {
            selectorStr = "\"" + item.selector.value().toLegacyCategory() + "\"";
        }
        logger->info("\ttexture id=\"{}\", (texture name=\"{}\"), applied configuration rule={}", item.textureId, item.textureName, selectorStr);
    }

    if (seen.empty()) {
        logger->info("\tnone");
    }
}

void Generator::logConfiguration(const Configuration& configuration) {
    std::stringstream ss;
    ss << configuration;
    logger->info("Loaded configuration: {}", ss.str());
}

std::optional<Selector> getConfigurationSelector(
        const Configuration& configuration,
        const ESFileContainer::CellInformation& cellInfo,
        const std::string& texture,
        const std::string& textureId
) {
    std::vector textures({texture, textureId});
    for (const auto &tex: textures) {
        writeCheckpoint();
        std::vector<Selector> selectors;
        if (cellInfo.name.has_value()) {
            selectors.emplace_back(tex, cellInfo.name.value());
            selectors.emplace_back(tex, "ANY_NAMED_CELL");
        }
        if (cellInfo.region.has_value() && !cellInfo.region->empty()) {
            selectors.emplace_back(tex, cellInfo.region.value());
        }
        selectors.emplace_back(tex);

        for (const auto &selector: selectors) {
            if (configuration.get(selector).has_value()) {
                return selector;
            }
        }
    }
    return std::nullopt;
}

std::string getObjectId(std::map<std::string, std::string>& meshIdCache, const std::string& objectPrefix, const ObjectPlacementPossibility& placement) {
    if (std::holds_alternative<ObjectId>(placement.idOrMesh)) {
        return std::get<ObjectId>(placement.idOrMesh).get();
    } else {
        auto& mesh = std::get<Mesh>(placement.idOrMesh);
        return toMeshId(meshIdCache, objectPrefix, mesh.get());
    }
}

const ObjectPlacementPossibility& Generator::getPlacement(const std::vector<ObjectPlacementPossibility>& placements,
                                                          const std::string& cat) {
    if (placements.empty()) {
        throw std::runtime_error(fmt::format(
                "Attempted to get mesh for placements, but no placements existed (category was '{}')", cat
        ));
    }

    auto found = placementDistributions.find(&placements);
    if (found == placementDistributions.end()) {
        std::vector<float> weights;
        weights.reserve(placements.size());
        for (const auto& placement: placements) weights.push_back(placement.chance);
        found = placementDistributions.emplace(&placements,
            boost::random::discrete_distribution<>(weights.begin(), weights.end())).first;
    }
    return placements.at(found->second(randomNumberSequence));
}


static float hashUnitFloat(const std::string& key) {
    const uint64_t hash = XXH3_64bits(key.data(), key.size());
    // Use the upper 24 bits so the result is stable and has enough precision for placement decisions.
    return static_cast<float>((hash >> 40) & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
}

static std::string patchHashKey(const PatchPlacementGroup& patch, int gridX, int gridY, const std::string& suffix) {
    return patch.name + ":" + std::to_string(gridX) + ":" + std::to_string(gridY) + ":" + suffix;
}

static float lerpFloat(float a, float b, float t) {
    return a + (b - a) * t;
}

static float smoothStep(float t) {
    return t * t * (3.0f - 2.0f * t);
}

static float angularPatchNoise(const std::array<float, 20>& edgeNoise, float deltaX, float deltaY) {
    // Noise is based on angle around the individual patch center, not on a world-space square grid.
    // This keeps patch borders organic/irregular without producing square block edges.
    static constexpr float pi = 3.14159265358979323846f;
    static constexpr float twoPi = pi * 2.0f;
    static constexpr int sectors = 20;

    float angle = std::atan2(deltaY, deltaX);
    if (angle < 0.0f) {
        angle += twoPi;
    }

    const float sectorFloat = angle / twoPi * static_cast<float>(sectors);
    const int sector0 = static_cast<int>(std::floor(sectorFloat)) % sectors;
    const int sector1 = (sector0 + 1) % sectors;
    const float t = smoothStep(sectorFloat - std::floor(sectorFloat));

    const float noise0 = edgeNoise[sector0];
    const float noise1 = edgeNoise[sector1];

    return (lerpFloat(noise0, noise1, t) * 2.0f) - 1.0f;
}

bool Generator::isInsidePatchAt(float posx, float posy, const PatchPlacementGroup& patch) {
    if (patch.cellSize <= 0 || patch.chance <= 0 || patch.placements.empty()) {
        return false;
    }

    const auto cellSize = static_cast<float>(patch.cellSize);
    const int baseGridX = static_cast<int>(floor(posx / cellSize));
    const int baseGridY = static_cast<int>(floor(posy / cellSize));

    // Check neighbouring patch cells too. A patch centered in a neighbouring
    // patch cell can overlap the current placement point.
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            const int gridX = baseGridX + dx;
            const int gridY = baseGridY + dy;

            const auto key = std::make_tuple(&patch, gridX, gridY);
            auto found = patchShapes.find(key);
            if (found == patchShapes.end()) {
                PatchShape shape{};
                shape.existence = hashUnitFloat(patchHashKey(patch, gridX, gridY, "exists"));
                if (shape.existence <= patch.chance) {
                    shape.centerX = static_cast<float>(gridX) * cellSize + hashUnitFloat(patchHashKey(patch, gridX, gridY, "centerX")) * cellSize;
                    shape.centerY = static_cast<float>(gridY) * cellSize + hashUnitFloat(patchHashKey(patch, gridX, gridY, "centerY")) * cellSize;
                    shape.radius = patch.radius.min;
                    if (patch.radius.max > patch.radius.min)
                        shape.radius += hashUnitFloat(patchHashKey(patch, gridX, gridY, "radius")) * (patch.radius.max - patch.radius.min);
                    if (patch.noise > 0)
                        for (int i = 0; i < 20; ++i)
                            shape.edgeNoise[i] = hashUnitFloat(patchHashKey(patch, gridX, gridY, "edgeNoise" + std::to_string(i)));
                }
                found = patchShapes.emplace(key, shape).first;
            }
            const auto& shape = found->second;
            if (shape.existence > patch.chance) continue;
            const float centerX = shape.centerX, centerY = shape.centerY;
            float radius = shape.radius;

            const float deltaX = posx - centerX;
            const float deltaY = posy - centerY;

            if (patch.noise > 0) {
                const float edgeNoise = angularPatchNoise(shape.edgeNoise, deltaX, deltaY);
                radius *= 1.0f + edgeNoise * patch.noise;
            }

            if ((deltaX * deltaX + deltaY * deltaY) <= radius * radius) {
                return true;
            }
        }
    }

    return false;
}

const PatchPlacementGroup* Generator::getPatchAt(float posx, float posy, const std::vector<PatchPlacementGroup>& patches) {
    for (const auto& patch: patches) {
        if (isInsidePatchAt(posx, posy, patch)) {
            return &patch;
        }
    }

    return nullptr;
}

bool Generator::isIntersecting(float circleX, float circleY, float radius, float squareCenterX, float squareCenterY, float squareWidth) {
    float distX = abs(circleX - squareCenterX);
    float distY = abs(circleY - squareCenterY);

    if (distX > (squareWidth / 2 + radius)) return false;
    if (distY > (squareWidth / 2 + radius)) return false;

    if (distX <= (squareWidth / 2)) return true;
    if (distY <= (squareWidth / 2)) return true;

    double cornerDist = pow(distX - squareWidth / 2, 2) + pow(distY - squareWidth / 2, 2);

    return (cornerDist <= pow(radius, 2));
}

bool Generator::isPlacedNearExcludedTexture(
        ESFileContainer& fc,
        const PlaceMeshesBehaviour& placeBehaviour,
        float posx,
        float posy
) {
    auto found = exclusionIndices.find(&placeBehaviour);
    if (found == exclusionIndices.end()) {
        ExclusionIndex index;
        for (const auto& exclusion : placeBehaviour.exclusions) {
            if (exclusion.distanceFromTexture.value_or(0) == 0) index.atTexture.insert(exclusion.texture);
            else index.withDistance.push_back(&exclusion);
        }
        if (!index.withDistance.empty()) {
            // Preserve original exception/diagnostic ordering for distance bans.
            index.atTexture.clear();
            index.withDistance.clear();
            for (const auto& exclusion : placeBehaviour.exclusions) index.withDistance.push_back(&exclusion);
        }
        found = exclusionIndices.emplace(&placeBehaviour, std::move(index)).first;
    }
    auto& index = found->second;
    if (!index.atTexture.empty()) {
        const auto tile = std::make_pair(static_cast<int>(floor(posx / LTEX_GRID_SIZE)),
            static_cast<int>(floor(posy / LTEX_GRID_SIZE)));
        const float centerX = static_cast<float>(tile.first) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2;
        const float centerY = static_cast<float>(tile.second) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2;
        // Keep the original exact boundary test and sample location.
        if (isIntersecting(posx, posy, 0, centerX, centerY, LTEX_GRID_SIZE)) {
            auto hit = index.tileMatches.find(tile);
            if (hit == index.tileMatches.end()) {
                const auto texture = fc.getLandTexture(centerX, centerY);
                const bool match = texture && (index.atTexture.contains(texture->getPath()) || index.atTexture.contains(texture->getID()));
                hit = index.tileMatches.emplace(tile, match).first;
            }
            if (hit->second) return true;
        }
    }
    // Nonzero distances retain the existing circle/tile algorithm exactly.
    for (const auto* exclusionPtr: index.withDistance) {
        const auto& exclusion = *exclusionPtr;
        auto exclusionDistance = static_cast<float>(exclusion.distanceFromTexture.value_or(0));

        // find every ltex square that could intersect
        float minX = posx - exclusionDistance;
        float minY = posy - exclusionDistance;
        float maxX = posx + exclusionDistance;
        float maxY = posy + exclusionDistance;

        std::set<std::pair<int, int>> possiblyIntersectingLtexIndexes;
        for (float x = minX; x <= maxX; x += static_cast<float>(LTEX_GRID_SIZE)) {
            for (float y = minY; y <= maxY; y += static_cast<float>(LTEX_GRID_SIZE)) {
                possiblyIntersectingLtexIndexes.insert({
                    static_cast<int>(floor(x / LTEX_GRID_SIZE)),
                    static_cast<int>(floor(y / LTEX_GRID_SIZE)),
                });
            }
        }

        std::vector<std::pair<int, int>> intersectingLtexIndexes;
        for (const auto& ltexIdx: possiblyIntersectingLtexIndexes) {
            bool doesIntersectExactly = isIntersecting(
                    posx, posy, exclusionDistance,
                    static_cast<float>(ltexIdx.first) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2,
                    static_cast<float>(ltexIdx.second) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2,
                    LTEX_GRID_SIZE
            );
            if (doesIntersectExactly) {
                intersectingLtexIndexes.push_back(ltexIdx);
            }
        }

        for (const auto& ltexIdx: intersectingLtexIndexes) {
            auto ltex = fc.getLandTexture(
                    static_cast<float>(ltexIdx.first) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2,
                    static_cast<float>(ltexIdx.second) * LTEX_GRID_SIZE + static_cast<float>(LTEX_GRID_SIZE) / 2
            );
            if (ltex && (exclusion.texture == ltex->getPath() || exclusion.texture == ltex->getID())) {
                return true;
            }
        }
    }
    return false;
}


static float positiveModulo(float value, float divisor) {
    float result = std::fmod(value, divisor);
    if (result < 0.0f) {
        result += divisor;
    }
    return result;
}

static bool isSameLandTexture(const ESLTexRef& ltex, const std::string& texturePath, const std::string& textureId) {
    if (!ltex) {
        return false;
    }
    return ltex->getPath() == texturePath || ltex->getID() == textureId;
}

static bool matchesLandTextureName(const std::string& configuredName, const ESLTexRef& ltex) {
    if (!ltex) {
        return false;
    }
    return configuredName == ltex->getPath() || configuredName == ltex->getID();
}

static bool matchesTextureIdentity(
        const std::string& configuredName,
        const std::string& texturePath,
        const std::string& textureId,
        const std::optional<Selector>& selector
) {
    if (configuredName == texturePath || configuredName == textureId) {
        return true;
    }
    if (selector.has_value()) {
        return configuredName == selector->texture || configuredName == selector->toLegacyCategory();
    }
    return false;
}

static bool behaviourBansTexture(const PlaceMeshesBehaviour& behaviour, const std::string& texturePath, const std::string& textureId) {
    for (const auto& exclusion: behaviour.exclusions) {
        if (exclusion.texture == texturePath || exclusion.texture == textureId) {
            return true;
        }
    }
    return false;
}

static bool neighbourIsAllowedByBlendAllowList(
        const PlaceMeshesBehaviour& currentBehaviour,
        const std::string& neighbourTexturePath,
        const std::string& neighbourTextureId,
        const std::optional<Selector>& neighbourSelector
) {
    if (currentBehaviour.blendNeighborAllow.empty()) {
        return true;
    }

    for (const auto& allowed: currentBehaviour.blendNeighborAllow) {
        if (matchesTextureIdentity(allowed, neighbourTexturePath, neighbourTextureId, neighbourSelector)) {
            return true;
        }
    }
    return false;
}

struct BlendNeighbourCandidate {
    ESLTexRef texture;
    Selector selector;
    std::reference_wrapper<const PlaceMeshesBehaviour> behaviour;
    float distanceToEdge;
};

static std::optional<BlendNeighbourCandidate> getBlendNeighbourCandidate(
        const Configuration& configuration,
        ESFileContainer& fc,
        const ESFileContainer::CellInformation& cellInformation,
        const PlaceMeshesBehaviour& currentBehaviour,
        float posx,
        float posy,
        const std::string& currentTexturePath,
        const std::string& currentTextureId
) {
    if (!currentBehaviour.blendNeighborTextures || currentBehaviour.blendNeighborRadius <= 0.0f) {
        return std::nullopt;
    }

    const float radius = currentBehaviour.blendNeighborRadius;
    const float gridSize = static_cast<float>(LTEX_GRID_SIZE);
    const float localX = positiveModulo(posx, gridSize);
    const float localY = positiveModulo(posy, gridSize);

    std::vector<std::tuple<float, float, float>> samples;
    auto addSample = [&](float distanceToEdge, float sampleX, float sampleY) {
        if (distanceToEdge <= radius) {
            samples.emplace_back(distanceToEdge, sampleX, sampleY);
        }
    };

    // Sample just across each nearby LTEX tile edge. If that tile has a configured rule,
    // its mesh pool can be used for a stochastic border blend.
    addSample(localX, posx - localX - 1.0f, posy);
    addSample(gridSize - localX, posx + (gridSize - localX) + 1.0f, posy);
    addSample(localY, posx, posy - localY - 1.0f);
    addSample(gridSize - localY, posx, posy + (gridSize - localY) + 1.0f);

    std::sort(samples.begin(), samples.end(), [](const auto& a, const auto& b) {
        return std::get<0>(a) < std::get<0>(b);
    });

    for (const auto& sample: samples) {
        const float distanceToEdge = std::get<0>(sample);
        const auto neighbourTexture = fc.getLandTexture(std::get<1>(sample), std::get<2>(sample));
        if (!neighbourTexture || isSameLandTexture(neighbourTexture, currentTexturePath, currentTextureId)) {
            continue;
        }

        const auto& neighbourTexturePath = neighbourTexture->getPath();
        const auto& neighbourTextureId = neighbourTexture->getID();

        const auto neighbourSelector = getConfigurationSelector(configuration, cellInformation, neighbourTexturePath, neighbourTextureId);
        if (!neighbourSelector.has_value()) {
            continue;
        }

        const auto neighbourBehaviourRef = configuration.get(neighbourSelector.value());
        if (!neighbourBehaviourRef.has_value() || !neighbourBehaviourRef->get().placeMeshesBehaviour.has_value()) {
            continue;
        }

        const auto& neighbourBehaviour = neighbourBehaviourRef->get().placeMeshesBehaviour.value();
        if (neighbourBehaviour.placements.empty()) {
            continue;
        }

        // No new blend ban list: existing sBan settings from both sections decide whether
        // this pair of textures is safe to blend.
        if (behaviourBansTexture(currentBehaviour, neighbourTexturePath, neighbourTextureId)) {
            continue;
        }
        if (behaviourBansTexture(neighbourBehaviour, currentTexturePath, currentTextureId)) {
            continue;
        }

        // Optional artistic filter: when present, blend only with explicitly allowed neighbours.
        if (!neighbourIsAllowedByBlendAllowList(currentBehaviour, neighbourTexturePath, neighbourTextureId, neighbourSelector)) {
            continue;
        }

        return BlendNeighbourCandidate{
                .texture = neighbourTexture,
                .selector = neighbourSelector.value(),
                .behaviour = std::cref(neighbourBehaviour),
                .distanceToEdge = distanceToEdge,
        };
    }

    return std::nullopt;
}

bool Generator::shouldSkipDueToTextureEdgeFade(
        ESFileContainer& fc,
        const PlaceMeshesBehaviour& placeBehaviour,
        float posx,
        float posy,
        const std::string& currentTexturePath,
        const std::string& currentTextureId
) {
    const float fadeDistance = placeBehaviour.textureEdgeFadeDistance;
    if (fadeDistance <= 0.0f) {
        return false;
    }

    const float gridSize = static_cast<float>(LTEX_GRID_SIZE);
    const float localX = positiveModulo(posx, gridSize);
    const float localY = positiveModulo(posy, gridSize);

    float nearestDifferentTextureEdge = fadeDistance;
    bool foundDifferentTextureEdge = false;

    auto checkEdge = [&](float distanceToEdge, float sampleX, float sampleY) {
        if (distanceToEdge > fadeDistance) {
            return;
        }
        const auto neighbour = fc.getLandTexture(sampleX, sampleY);
        if (!isSameLandTexture(neighbour, currentTexturePath, currentTextureId)) {
            nearestDifferentTextureEdge = std::min(nearestDifferentTextureEdge, distanceToEdge);
            foundDifferentTextureEdge = true;
        }
    };

    // Sample just across each nearby LTEX tile edge. Only fade when the neighbour is a different texture.
    checkEdge(localX, posx - localX - 1.0f, posy);
    checkEdge(gridSize - localX, posx + (gridSize - localX) + 1.0f, posy);
    checkEdge(localY, posx, posy - localY - 1.0f);
    checkEdge(gridSize - localY, posx, posy + (gridSize - localY) + 1.0f);

    if (!foundDifferentTextureEdge) {
        return false;
    }

    const float t = std::clamp(nearestDifferentTextureEdge / fadeDistance, 0.0f, 1.0f);
    const float minChance = std::clamp(placeBehaviour.textureEdgeFadeMinChance, 0.0f, 1.0f);
    const float keepChance = minChance + (1.0f - minChance) * smoothStep(t);

    const int hx = static_cast<int>(std::floor(posx));
    const int hy = static_cast<int>(std::floor(posy));
    const float roll = hashUnitFloat("textureEdgeFade:" + currentTextureId + ":" + std::to_string(hx) + ":" + std::to_string(hy));

    return roll > keepChance;
}

float Generator::getRandom(float min, float max) {
    // A fixed nonzero jitter is a valid offset. Boost's uniform_real retries
    // forever when both endpoints are equal, so resolve that degenerate range
    // directly. All formerly completing random draws retain their old order.
    if (min == max) return min;
    // Using boost because uniform_real produces consistent output across platforms
    boost::uniform_real<float> dist(min, max);
    return dist(randomNumberSequence);
}

void Generator::generate() {
    try {
        MutableEsp esp;
        doGenerate(esp, [](const Configuration& cfg, ESFileContainer&, const MutableEsp&, const GridId&) { return true; });
    } catch (const WriteCancelled&) {
        throw;
    } catch (std::exception& e) {
        sendFailure(e);
    } catch (...) {
        std::runtime_error e("Unknown non-standard exception during generation");
        sendFailure(e);
    }
}

bool Generator::hasCellBeenChanged(const Configuration& cfg, ESFileContainer& fc, const MutableEsp& esp, const GridId& g, const RegenerateOptions& options) {
    auto file = fc.getLandFile(g.x, g.y);
    auto filename = file->getFilePath().filename().string();
    if (options.basePlugins.find(filename) != options.basePlugins.end()) {
        logger->info("Cell {} was last modified by {}, which is in the list of base plugins. Not regenerating", g, filename);
        return false;
    }
    logger->info("Cell {} was last modified by {} and is a candidate for regeneration", g, filename);

    const auto& cellIter = esp.exteriorCells.find(g);
    if (cellIter == esp.exteriorCells.end()) {
        if (options.regenerateWhenEmpty) {
            logger->info("Cell {} should be regenerated as there are no groundcover records in the plugin to patch and regenerate when empty is set to true", g);
            return true;
        } else {
            logger->info("Cell {} should be not be regenerated. Although it is empty, regenerate when empty is set to false", g);
            return false;
        }
    }

    bool hasFloatingGrass = false;
    if (options.regenerateIfFloatingGroundcover) {
        for (const auto& reference: cellIter->second->references) {
            writeCheckpoint();
            auto expectedZ = fc.getHeightAt(reference.position.x, reference.position.y) + cfg.globalZOffset;
            auto delta = fabs(expectedZ - reference.position.z);
            if (delta > PositionUpdater::MAX_ALLOWED_Z_ERROR) {
                logger->info("Found object instance {} with a height of {}, but expected it to have a height of around {}. The delta {} was greater than {}",
                             reference.name, reference.position.z, expectedZ, delta, PositionUpdater::MAX_ALLOWED_Z_ERROR);
                hasFloatingGrass = true;
                break;
            }
        }
    }

    if (options.regenerateIfFloatingGroundcover && !hasFloatingGrass) {
        logger->info("Should skip regeneration of {}, as no floating groundcover was detected", g);
        return false;
    }

    logger->info("Marking cell {} as needing regeneration", g);
    return true;
}

void Generator::generateFromExisting(const fs::path& existingPlugin, const RegenerateOptions& regenerateOptions) {
    try {
        MutableEsp esp;

        sendStatusUpdate(0, fmt::format("Loading plugin: {}", existingPlugin.filename().string()));
        try {
            esp.load(existingPlugin);
        } catch (std::exception& e) {
            std::throw_with_nested(std::runtime_error("Failed to load plugin " + existingPlugin.string()));
        }

        doGenerate(esp, [this, regenerateOptions] (const Configuration& cfg, ESFileContainer& fc, const MutableEsp& esp,const GridId& g) { return this->hasCellBeenChanged(cfg, fc, esp, g, regenerateOptions); }, existingPlugin);
    } catch (const WriteCancelled&) {
        throw;
    } catch (std::exception& e) {
        sendFailure(e);
    } catch (...) {
        std::runtime_error e("Unknown non-standard exception during regeneration");
        sendFailure(e);
    }
}

void Generator::doGenerate(MutableEsp& esp, const std::function<bool(const Configuration& cfg, ESFileContainer&,const MutableEsp&,const GridId&)>& cellUpdatePredicate,
    const fs::path& separatelyLoadedTarget) {
    if (mFiles.size() == 0) {
        throw std::runtime_error("No files to process");
    }

    placementDistributions.clear();
    patchShapes.clear();
    exclusionIndices.clear();
    auto startTime = std::chrono::steady_clock::now();
    auto stageStart = startTime;
    auto finishStage = [&](const char* stage) {
        const auto now = std::chrono::steady_clock::now();
        logger->info("Timing: {} = {:.3f} seconds", stage, std::chrono::duration<double>(now - stageStart).count());
        stageStart = now;
    };

    sendStatusUpdate(0, "Loading configuration (ini) file");

    const auto configuration = loadConfigurationFromIni(logger, mIniLoc);
    logConfiguration(configuration);
    finishStage("configuration");

    // Use only the configuration explicitly associated with this operation.
    // A manually supplied plugin list must not silently inherit filtering from
    // some unrelated, automatically discovered OpenMW installation.
    auto selectedConfigPath = mOpenMwConfigPath;
    if (selectedConfigPath.empty() && configuration.lawnmowerEnabled && configuration.lawnmowerMeshClearance) {
        selectedConfigPath = configuration.lawnmowerOpenMwConfig;
        if (!selectedConfigPath.empty() && selectedConfigPath.is_relative())
            selectedConfigPath = mIniLoc.parent_path() / selectedConfigPath;
    }
    std::optional<OpenMwConfig> selectedConfig;
    if (!selectedConfigPath.empty()) {
        std::ifstream probe(selectedConfigPath);
        if (!fs::is_regular_file(selectedConfigPath) || !probe)
            throw std::runtime_error("Cannot read selected OpenMW configuration: " + selectedConfigPath.string());
        selectedConfig = loadOpenMwCfg(selectedConfigPath);
    }
    std::vector<fs::path> excludedTargets{mOut};
    if (!separatelyLoadedTarget.empty()) excludedTargets.push_back(separatelyLoadedTarget);
    if (selectedConfig && !selectedConfig->pluginRolesComplete)
        logger->warn("Groundcover input filtering disabled: selected OpenMW configuration uses role or provider syntax that this importer cannot fully resolve; retaining uncertain plugins as world inputs.");
    const auto selectedInputs = selectWorldInputFiles(mFiles, selectedConfig ? &*selectedConfig : nullptr, excludedTargets);
    if (selectedInputs.worldFiles.empty())
        throw std::runtime_error("No world plugins remain after excluding groundcover and the output/target plugin. Select the game's content plugins.");
    logger->info("World inputs: {} plugins; excluded {} groundcover-only inputs and {} output/target inputs from terrain and object indexing",
        selectedInputs.worldFiles.size(), selectedInputs.excludedGroundcover.size(), selectedInputs.excludedOutputOrTarget.size());
    for (const auto& path : selectedInputs.excludedGroundcover)
        logger->info("Excluded groundcover world input: {}", path.string());
    for (const auto& path : selectedInputs.excludedOutputOrTarget)
        logger->info("Excluded output/target world input: {}", path.string());
    const std::set<fs::path> worldPaths(selectedInputs.worldFiles.begin(), selectedInputs.worldFiles.end());
    const std::set<fs::path> targetPaths(selectedInputs.excludedOutputOrTarget.begin(), selectedInputs.excludedOutputOrTarget.end());
    bool needsPlacementMetadata = false;
    if (configuration.lawnmowerEnabled && configuration.lawnmowerMeshClearance) {
        for (const auto& entry : configuration) {
            if (!entry.second.placeMeshesBehaviour) continue;
            const auto inspect = [&](const auto& placements) {
                for (const auto& placement : placements)
                    if (std::holds_alternative<ObjectId>(placement.idOrMesh)) needsPlacementMetadata = true;
            };
            inspect(entry.second.placeMeshesBehaviour->placements);
            for (const auto& patch : entry.second.placeMeshesBehaviour->patches) inspect(patch.placements);
        }
    }
    StaticModelMetadataIndex placementModels;
    finishStage("world input selection");
    int pluginProgress = 0;
    ESFileContainer fc = ESFileContainer();
    for (const auto& filePath: mFiles) {
        writeCheckpoint();
        std::string fileName = filePath.filename().string();
        const bool worldInput = worldPaths.contains(filePath);
        if (!worldInput && !needsPlacementMetadata) { ++pluginProgress; continue; }
        if (worldInput) logger->info("Loading plugin: {}", filePath.string());
        else logger->info("Reading placement definitions only: {}", filePath.string());
        sendStatusUpdate(pluginProgress++ / (float)mFiles.size() * 100,
            (worldInput ? "Loading: " : "Reading placement definitions: ") + fileName);
        try {
            if (worldInput) {
                const auto file = fc.loadDataFile(filePath, configuration.lawnmowerEnabled && configuration.lawnmowerIgnoreOrganicPlants,
                    needsPlacementMetadata || (configuration.lawnmowerEnabled && configuration.lawnmowerMeshClearance),
                    configuration.lawnmowerEnabled && configuration.lawnmowerMeshClearance && configuration.lawnmowerArchitectureClearance);
                if (needsPlacementMetadata) applyPlacementModels(*file, placementModels);
            } else {
                loadPlacementModels(filePath, placementModels);
            }
        } catch (std::exception& e) {
            std::throw_with_nested(std::runtime_error("Failed to load plugin " + fileName));
        }
    }
    sendStatusUpdate(100, "Loaded all files");
    finishStage("world plugin loading and placement definitions");
    if (configuration.lawnmowerEnabled) {
        const auto& stats = fc.getReferenceResolutionStats();
        logger->info("Lawnmower reference resolution: {} entries, {} superseded, {} deleted winners, {} moved winners, {} active references, {} invalid MAST slots kept isolated",
            stats.entries, stats.overrides, stats.deleted, stats.moved, stats.active, stats.invalidMasterSlots);
    }
    if (configuration.lawnmowerIgnoreOrganicPlants && fc.getUnidentifiedContainerMetadataCount() != 0) {
        logger->warn("Skipped {} object records without a usable NAME while collecting plant metadata. Other valid organic-plant IDs remain eligible for exemption.", fc.getUnidentifiedContainerMetadataCount());
    }
    if (configuration.lawnmowerIgnoreOrganicPlants && fc.getAmbiguousContainerMetadataCount() != 0) {
        logger->warn("Found {} object records with conflicting NAMEs. Only their recovered IDs are affected; unrelated valid organic-plant IDs remain eligible for exemption.", fc.getAmbiguousContainerMetadataCount());
    }

    finishStage("exterior reference resolution");
    std::map<std::string, std::string> meshIdCache;
    std::map<GridId, std::vector<ObjectInstance>> placedInstances;

    const auto& cells = fc.getExteriorCellCoordinates();
    auto sortedCells = std::vector<GridId>(cells.begin(), cells.end());
    std::sort(sortedCells.begin(), sortedCells.end());

    std::unique_ptr<SolidAssets> solidAssets;
    if (configuration.lawnmowerEnabled && configuration.lawnmowerMeshClearance) {
        // An enabled feature must not silently run without its configured VFS.
        // The resolver reports missing/unsupported individual models, but an
        // unavailable OpenMW configuration is a generation failure.
        solidAssets = std::make_unique<SolidAssets>(selectedConfigPath, logger, sendStatusUpdate);
    }

    // Separate ID and mesh keys avoid allocating a prefixed string for every
    // generated tuft. Only cache misses need a diagnostic display key.
    std::array<std::map<std::string, std::shared_ptr<const SolidModel>>, 2> placementModelCaches;
    std::set<std::string> placementFallbacks;
    auto getPlacementModel = [&](const ObjectPlacementPossibility& placement) -> std::shared_ptr<const SolidModel> {
        if (!solidAssets) return nullptr;
        const bool byId = std::holds_alternative<ObjectId>(placement.idOrMesh);
        const auto& value = byId ? std::get<ObjectId>(placement.idOrMesh).get() : std::get<Mesh>(placement.idOrMesh).get();
        auto& cache = placementModelCaches[byId ? 1 : 0];
        const auto cached = cache.find(value);
        if (cached != cache.end()) return cached->second;
        const std::string* modelPath = byId ? placementModels.find(value) : &value;
        auto model = modelPath ? solidAssets->get(*modelPath) : nullptr;
        if (!model || !model->visualBounds.valid || !model->visualBoundsReliable) {
            const auto key = std::string(byId ? "id:" : "mesh:") + value;
            placementFallbacks.insert(key);
            logger->warn("Solid clearance cannot obtain a reliable visual bound for placement {}. This placement uses its origin plus explicit fSolidClearance/fPatchSolidClearance; complete mesh coverage is not established.", key);
            model.reset();
        }
        cache.emplace(value, model);
        return model;
    };

    float maximumPlacementReach = 0.0f;
    float maximumRootReach = 0.0f;
    float maximumPlacementMargin = 0.0f;
    // Resolve each unique placement once, before building the CELL index. The
    // maximum possible rotated envelope makes that index valid for all final
    // mesh choices, scales and terrain-aligned rotations.
    for (const auto& entry: configuration) {
        writeCheckpoint();
        if (!configuration.lawnmowerEnabled || !entry.second.placeMeshesBehaviour) continue;
        const auto collectPlacement = [&](const ObjectPlacementPossibility& placement) {
            const auto& scales = placement.scaleRandomization;
            if ((solidAssets || placement.solidClearance > 0.0f)
                && (!std::isfinite(scales.min) || !std::isfinite(scales.max) || scales.min > scales.max)) {
                throw std::runtime_error("Solid clearance requires a finite, ordered placement scale range in " + entry.first.toLegacyCategory());
            }
            const float scale = std::clamp(scales.max, 0.5f, 2.0f);
            maximumPlacementMargin = std::max(maximumPlacementMargin, placement.solidClearance * scale);
            maximumRootReach = std::max(maximumRootReach, scale * std::max(
                configuration.lawnmowerGeneratedFootprint, configuration.lawnmowerPatchFootprint));
            // Root footprints also exist for placements without a resolved mesh.
            if (solidAssets && (configuration.lawnmowerArchitectureClearance || configuration.lawnmowerStaticFootprint))
                maximumPlacementReach = std::max(maximumPlacementReach, scale * std::max(
                    configuration.lawnmowerGeneratedFootprint, configuration.lawnmowerPatchFootprint));
            if (const auto model = getPlacementModel(placement)) {
                maximumPlacementReach = std::max(maximumPlacementReach, maximumRotatedReach(model->visualBounds, scale));
            }
        };
        for (const auto& placement: entry.second.placeMeshesBehaviour->placements) collectPlacement(placement);
        for (const auto& patch: entry.second.placeMeshesBehaviour->patches) {
            for (const auto& placement: patch.placements) collectPlacement(placement);
        }
    }

    finishStage("resource lookup and placement models");
    std::map<GridId, std::vector<LawnmowerBlocker>> lawnmowerBlockerCache;
    std::size_t ignoredOrganicPlantReferences = 0;
    std::size_t meshBackedSolidReferences = 0;
    std::size_t fallbackSolidReferences = 0;
    std::size_t architectureExplicitReferences = 0, architectureVisualReferences = 0, architectureFallbackReferences = 0;
    std::size_t genericExplicitReferences = 0;
    std::size_t footprintVisual = 0, footprintExplicit = 0, footprintFallback = 0;
    std::set<std::string> solidFallbackWarnings;
    BlockerBaseCache blockerBaseCache;
    const auto resolveBase = [&](const std::string& id) {
        return resolveBlockerBase(configuration, solidAssets != nullptr, id,
            [&](const std::string& name) { return fc.getStaticModelPath(name); },
            [&](const std::string& name) { return fc.getDoorModelPath(name); },
            [&](const std::string& name) { return fc.getContainerMetadata(name); },
            [&](const std::string& path, bool visual, bool footprint) { return solidAssets->get(path, visual, footprint); });
    };
    auto getLawnmowerBlockersForCell = [&](const GridId& cell) -> const std::vector<LawnmowerBlocker>& {
        auto cached = lawnmowerBlockerCache.find(cell);
        if (cached != lawnmowerBlockerCache.end()) return cached->second;

        std::vector<LawnmowerBlocker> blockers;
        if (configuration.lawnmowerEnabled) {
            for (const auto* reference: fc.getExteriorCellReferenceView(cell.x, cell.y)) {
                writeCheckpoint();
                const auto& ref = *reference;
                if (ref.name.empty() || !finiteReferencePosition(ref)) continue;
                const auto& base = blockerBaseCache.get(ref.name, resolveBase);
                if (base.disposition == BlockerBaseProperties::Disposition::Skipped) continue;
                if (base.disposition == BlockerBaseProperties::Disposition::OrganicPlant) {
                    ++ignoredOrganicPlantReferences;
                    continue;
                }
                const bool smallFlora = base.smallFlora;
                const bool footprint = base.footprint;
                float blockerRadius = base.radius;
                float patchPadding = base.patchPadding;
                if (base.scaleDownVegetation) {
                    const float clearanceScale = std::min(ref.scale, 1.0f);
                    blockerRadius *= clearanceScale;
                    patchPadding *= clearanceScale;
                }
                LawnmowerBlocker blocker{
                    .x = ref.position.x,
                    .y = ref.position.y,
                    .radius = blockerRadius,
                    .patchPadding = patchPadding,
                    .name = ref.name,
                    .smallFlora = smallFlora,
                };
                const auto* path = base.modelPath;
                const auto architecture = base.architecture;
                const bool genericExplicit = base.genericExplicit;
                if (base.geometryCandidate) {
                    const bool isArchitecture = architecture != ArchitectureClearance::None;
                    const auto& model = base.model;
                    if (model) {
                        try {
                            blocker.transform = makeSolidTransform(
                                {ref.position.x, ref.position.y, ref.position.z},
                                {ref.position.xrot, ref.position.yrot, ref.position.zrot}, std::clamp(ref.scale, 0.5f, 2.0f));
                            blocker.worldBounds = transformSolidBounds(model->collisionBounds, blocker.transform);
                            if (blocker.worldBounds.valid) {
                                blocker.prepared = prepareSolidReference(*model, blocker.transform);
                                blocker.model = model;
                            }
                        } catch (const std::exception&) {
                            // Malformed reference transforms cannot justify a
                            // solid-geometry exemption from legacy clearance.
                        }
                    }
                    if (blocker.model) {
                        if (footprint) {
                            blocker.staticFootprint = true;
                            blocker.footprintPadding = configuration.lawnmowerStaticFootprintPadding;
                            // Same compact safety margin for base grass and flower roots.
                            blocker.patchPadding = 0.0f;
                            if (model->includesVisualSurface) ++footprintVisual;
                            else {
                                ++footprintExplicit;
                                if (model->visualBounds.valid || !model->visualBoundsReliable) {
                                    const auto key = ref.name + ":footprint-visible:" + *path;
                                    if (solidFallbackWarnings.insert(key).second)
                                        logger->warn("Static footprint {} uses explicit collision only; complete visible coverage is not established for {}.", ref.name, *path);
                                }
                            }
                        } else if (isArchitecture) {
                            blocker.architecture = architecture;
                            blocker.patchPadding = configuration.lawnmowerArchitecturePatchPadding;
                            if (genericExplicit) ++genericExplicitReferences;
                            else if (model->usesVisualFallback) ++architectureVisualReferences;
                            else ++architectureExplicitReferences;
                        } else ++meshBackedSolidReferences;
                    } else {
                        if (footprint) ++footprintFallback;
                        else if (isArchitecture) ++architectureFallbackReferences;
                        else ++fallbackSolidReferences;
                        const auto warningKey = ref.name + (path ? ":" + *path : ":no-model");
                        if (solidFallbackWarnings.insert(warningKey).second) {
                            logger->warn("Solid clearance has no supported geometry/transform for {} (model {}). Keeping the configured legacy radius; full solid-body coverage is not established.",
                                ref.name, path ? *path : std::string("unavailable"));
                        }
                    }
                }
                const float indexMargin = std::max({configuration.lawnmowerPatches ? std::max(blocker.patchPadding, 0.0f) : 0.0f,
                    blocker.smallFlora ? 0.0f : maximumPlacementMargin, blocker.footprintPadding});
                if (blocker.model) blocker.influenceBounds = expandHorizontalBounds(blocker.worldBounds, maximumPlacementReach + indexMargin);
                else {
                    const float reach = blocker.radius + indexMargin;
                    blocker.influenceBounds = {{blocker.x - reach, blocker.y - reach, 0}, {blocker.x + reach, blocker.y + reach, 0}, true};
                }
                // Final grass envelopes use only their root width in XY; visual
                // mesh bounds contribute Z. Keep the older CELL shortlist intact,
                // but use the actual maximum root reach for safe subcell pruning.
                blocker.bucketBounds = clearanceBucketBounds(blocker, maximumRootReach, indexMargin);
                blockers.push_back(std::move(blocker));
            }
        }
        return lawnmowerBlockerCache.emplace(cell, std::move(blockers)).first->second;
    };

    // A blocker is indexed into every destination CELL its geometry can affect,
    // including placement mesh reach and the largest configured margin. This
    // does the neighboring-CELL work once instead of scanning nine source lists
    // for every grass candidate. The source vectors remain stable in the map.
    std::map<GridId, std::vector<const LawnmowerBlocker*>> lawnmowerInfluenceCache;
    struct WideBlocker { const LawnmowerBlocker* blocker; SolidBounds bounds; };
    std::vector<WideBlocker> wideBlockers;
    std::set<GridId> completedWideCells;
    // Footprints can cross cell boundaries even with legacy DeepClean off.
    const bool deepClearance = configuration.lawnmowerDeepClean || (solidAssets && configuration.lawnmowerStaticFootprint);
    if (configuration.lawnmowerEnabled && deepClearance) {
        const auto referenceCells = fc.getExteriorReferenceCellCoordinates();
        std::size_t indexedCells = 0;
        for (const auto& cell: referenceCells) {
            writeCheckpoint();
            if (indexedCells % 64 == 0) sendStatusUpdate(
                static_cast<int>(indexedCells * 100 / std::max<std::size_t>(referenceCells.size(), 1)),
                "Indexing object clearance: " + std::to_string(indexedCells) + "/" + std::to_string(referenceCells.size()));
            ++indexedCells;
            for (const auto& blocker: getLawnmowerBlockersForCell(cell)) {
                writeCheckpoint();
                const auto& influence = blocker.influenceBounds;
                const double minX = std::floor(static_cast<double>(influence.min.x) / CELL_SIZE);
                const double minY = std::floor(static_cast<double>(influence.min.y) / CELL_SIZE);
                const double maxX = std::floor(static_cast<double>(influence.max.x) / CELL_SIZE);
                const double maxY = std::floor(static_cast<double>(influence.max.y) / CELL_SIZE);
                // Extremely wide custom geometry is kept in a short overflow
                // list rather than allocating an unbounded number of buckets.
                // It is culled once when a destination CELL is first queried.
                if (!std::isfinite(minX) || !std::isfinite(minY) || !std::isfinite(maxX) || !std::isfinite(maxY)
                    || minX < std::numeric_limits<int>::min() || minY < std::numeric_limits<int>::min()
                    || maxX >= std::numeric_limits<int>::max() || maxY >= std::numeric_limits<int>::max()
                    || (maxX - minX + 1) * (maxY - minY + 1) > 4096.0) {
                    wideBlockers.push_back({&blocker, influence});
                    continue;
                }
                for (int x = static_cast<int>(minX); x <= static_cast<int>(maxX); ++x) {
                    for (int y = static_cast<int>(minY); y <= static_cast<int>(maxY); ++y) {
                        lawnmowerInfluenceCache[GridId(x, y)].push_back(&blocker);
                    }
                }
            }
        }
    }

    std::optional<GridId> lastLawnmowerCell;
    const std::vector<const LawnmowerBlocker*>* lastLawnmowerBlockers = nullptr;
    auto getCellInfluencingBlockers = [&](float posx, float posy) -> const std::vector<const LawnmowerBlocker*>& {
        const auto cell = GridId::fromPosition(posx, posy);
        if (lastLawnmowerCell && *lastLawnmowerCell == cell) return *lastLawnmowerBlockers;
        auto found = lawnmowerInfluenceCache.find(cell);
        if (!deepClearance && found == lawnmowerInfluenceCache.end()) {
            auto& values = lawnmowerInfluenceCache[cell];
            for (const auto& blocker: getLawnmowerBlockersForCell(cell)) values.push_back(&blocker);
            found = lawnmowerInfluenceCache.find(cell);
        }
        if (found == lawnmowerInfluenceCache.end()) found = lawnmowerInfluenceCache.emplace(cell, std::vector<const LawnmowerBlocker*>{}).first;
        if (deepClearance && !wideBlockers.empty() && completedWideCells.insert(cell).second) {
            const double minX = static_cast<double>(cell.x) * CELL_SIZE;
            const double minY = static_cast<double>(cell.y) * CELL_SIZE;
            for (const auto& wide: wideBlockers) {
                if (wide.bounds.max.x >= minX && wide.bounds.min.x <= minX + CELL_SIZE
                    && wide.bounds.max.y >= minY && wide.bounds.min.y <= minY + CELL_SIZE) found->second.push_back(wide.blocker);
            }
        }
        lastLawnmowerCell = cell;
        lastLawnmowerBlockers = &found->second;
        return *lastLawnmowerBlockers;
    };

    // Shortlists are bounded to one source cell's generation. Pointers remain
    // stable until all pending clearance work for that source cell has joined.
    std::map<GridId, std::vector<const LawnmowerBlocker*>> clearanceBuckets;
    auto getInfluencingBlockers = [&](float posx, float posy) -> const std::vector<const LawnmowerBlocker*>& {
        const GridId bucket(static_cast<int>(std::floor(static_cast<double>(posx) / LTEX_GRID_SIZE)),
            static_cast<int>(std::floor(static_cast<double>(posy) / LTEX_GRID_SIZE)));
        auto found = clearanceBuckets.find(bucket);
        if (found != clearanceBuckets.end()) return found->second;
        auto& values = clearanceBuckets[bucket];
        const double minX = static_cast<double>(bucket.x) * LTEX_GRID_SIZE;
        const double minY = static_cast<double>(bucket.y) * LTEX_GRID_SIZE;
        for (const auto* blocker : getCellInfluencingBlockers(posx, posy)) {
            const auto& bounds = blocker->bucketBounds;
            // Malformed legacy radii must not acquire a new pruning exemption.
            const bool uncertain = !std::isfinite(bounds.min.x) || !std::isfinite(bounds.min.y)
                || !std::isfinite(bounds.max.x) || !std::isfinite(bounds.max.y)
                || bounds.min.x > bounds.max.x || bounds.min.y > bounds.max.y;
            // Outward rounding retains contact at bucket boundaries.
            if (uncertain || (std::nextafter(bounds.max.x, std::numeric_limits<float>::infinity()) >= minX
                && std::nextafter(bounds.min.x, -std::numeric_limits<float>::infinity()) <= minX + LTEX_GRID_SIZE
                && std::nextafter(bounds.max.y, std::numeric_limits<float>::infinity()) >= minY
                && std::nextafter(bounds.min.y, -std::numeric_limits<float>::infinity()) <= minY + LTEX_GRID_SIZE))
                values.push_back(blocker);
        }
        return values;
    };

    auto isCutByBlockers = [&](const std::vector<const LawnmowerBlocker*>& blockers, float posx, float posy, bool forPatch = false,
            const SolidBounds* placementBounds = nullptr, float solidClearance = 0.0f, bool includeLegacy = true,
            float groundZ = 0.0f, float terrainZ = 0.0f) {
        if (!configuration.lawnmowerEnabled) return false;
        for (const auto* blocker: blockers) {
            const float patchMargin = forPatch ? std::max(blocker->patchPadding, 0.0f) : 0.0f;
            const float margin = std::max({patchMargin, blocker->smallFlora ? 0.0f : solidClearance, blocker->footprintPadding});
            if (blocker->model) {
                // Geometry-backed solids never participate in pre-jitter
                // origin-circle cuts. Their final, transformed envelopes do.
                if (placementBounds == nullptr) continue;
                auto bounds = expandHorizontalBounds(*placementBounds, margin);
                if (blocker->staticFootprint)
                    bounds = staticFootprintPlacementBounds(bounds, blocker->worldBounds, terrainZ, groundZ);
                else if (blocker->architecture != ArchitectureClearance::None)
                    bounds = architecturePlacementBounds(bounds, blocker->worldBounds, groundZ,
                        blocker->architecture == ArchitectureClearance::Building);
                if (solidBoundsOverlap(blocker->worldBounds, bounds)
                    && intersectsSolidModel(blocker->prepared, bounds)) return true;
            } else if (includeLegacy) {
                const float diffX = posx - blocker->x;
                const float diffY = posy - blocker->y;
                const float radius = blocker->radius + margin;
                if ((diffX * diffX + diffY * diffY) <= radius * radius) return true;
            }
        }
        return false;
    };

    auto isCutByLawnmower = [&](float posx, float posy, bool forPatch = false) {
        return configuration.lawnmowerEnabled && isCutByBlockers(getInfluencingBlockers(posx, posy), posx, posy, forPatch);
    };
    finishStage("object clearance index");
    ParallelWork clearanceWorkers;
    logger->info("Performance: {} collision workers; 512-unit object buckets; exact placement RNG order retained", clearanceWorkers.size());

    if (configuration.lawnmowerEnabled) {
        const auto optionalSetting = [](const std::optional<float>& value) {
            return value.has_value() ? fmt::format("{}", value.value()) : std::string("inherit");
        };
        logger->info("Lawnmower object cutting is enabled. DeepClean={}, patchAware={}, patchPadding={}, ignoreOrganicPlants={}, treeRadius={}, treePatchPadding={}, smallFloraRadius={}, smallFloraPatchPadding={}, scaleDownVegetation={}, meshClearance={}, generatedFootprint={}, patchFootprint={}",
            deepClearance, configuration.lawnmowerPatches, configuration.lawnmowerPatchPadding,
            configuration.lawnmowerIgnoreOrganicPlants, configuration.lawnmowerTreeRadius, configuration.lawnmowerTreePatchPadding,
            optionalSetting(configuration.lawnmowerSmallFloraRadius), optionalSetting(configuration.lawnmowerSmallFloraPatchPadding),
            configuration.lawnmowerScaleDownVegetation, configuration.lawnmowerMeshClearance,
            configuration.lawnmowerGeneratedFootprint, configuration.lawnmowerPatchFootprint);
        if (solidAssets) logger->info("Solid clearance uses OpenMW configuration {}. Maximum generated mesh reach={}, maximum explicit placement margin={}. Geometry-backed trees/rocks replace origin-radius cutting; small-flora policy is retained.",
            solidAssets->configurationPath().string(), maximumPlacementReach, maximumPlacementMargin);
        if (configuration.lawnmowerLegacyObjectPatchPadding)
            logger->info("Legacy non-marker object patch padding: {} (explicit no-grass markers retain global margin)", *configuration.lawnmowerLegacyObjectPatchPadding);
        if (solidAssets) logger->info("Architecture clearance: enabled={}, geometry-only patch padding={}",
            configuration.lawnmowerArchitectureClearance, configuration.lawnmowerArchitecturePatchPadding);
    } else {
        logger->info("Lawnmower object cutting is disabled");
    }

    using generation_snapshot::Writer;
    using generation_snapshot::Reader;
    using generation_snapshot::Bytes;
    GenerationCache cellCache;
    std::size_t reusedCells = 0, generatedCells = 0, invalidCellPayloads = 0;
    std::map<const SolidModel*, Bytes> modelIdentities;
    auto modelIdentity = [&](const SolidModel* model) -> const Bytes& {
        auto found = modelIdentities.find(model);
        if (found == modelIdentities.end()) found = modelIdentities.emplace(model, generation_snapshot::modelIdentity(model)).first;
        return found->second;
    };
    Writer globalInputs;
    globalInputs.digest(generation_snapshot::configurationIdentity(configuration));
    for (const auto& models : placementModelCaches) {
        globalInputs.u64(models.size());
        for (const auto& [name, model] : models) { globalInputs.text(name); globalInputs.digest(modelIdentity(model.get())); }
    }
    globalInputs.real(maximumPlacementReach); globalInputs.real(maximumPlacementMargin); globalInputs.real(maximumRootReach);
    std::map<GridId, Bytes> terrainIdentities;
    std::map<const LawnmowerBlocker*, Bytes> blockerIdentities;
    double maxJitter = 0.0, maxBanDistance = 0.0;
    bool finiteCacheRange = true;
    for (const auto& [selector, behaviour] : configuration) {
        if (!behaviour.placeMeshesBehaviour) continue;
        const auto& value = *behaviour.placeMeshesBehaviour;
        auto jitter = [&](const ObjectPlacementPossibility& placement) {
            const double reach = std::max(std::abs(static_cast<double>(placement.positionRandomization.min)),
                std::abs(static_cast<double>(placement.positionRandomization.max)));
            if (!std::isfinite(reach)) finiteCacheRange = false;
            else maxJitter = std::max(maxJitter, reach);
        };
        for (const auto& placement : value.placements) jitter(placement);
        for (const auto& patch : value.patches) for (const auto& placement : patch.placements) jitter(placement);
        for (const auto& exclusion : value.exclusions) maxBanDistance = std::max(maxBanDistance, static_cast<double>(exclusion.distanceFromTexture.value_or(0)));
    }
    // Include adjacent terrain vertices, cross-tile texture/edge samples and
    // every configured distance ban. Unusually broad configurations simply
    // regenerate instead of constructing unbounded checkpoint dependencies.
    const double terrainHalo = maxJitter + std::max(1024.0, maxBanDistance + 1024.0);
    auto makeCellKey = [&](const GridId& source) -> Bytes {
        if (cellCache.directory().empty() || !finiteCacheRange || terrainHalo > CELL_SIZE * 3.0) return {};
        Writer key;
        key.digest(globalInputs.bytes);
        key.u32(static_cast<std::uint32_t>(source.x)); key.u32(static_cast<std::uint32_t>(source.y));
        key.text(generation_snapshot::rngText(randomNumberSequence));
        const auto information = fc.getCellInformation(source.x, source.y);
        key.u32(information.name.has_value()); if (information.name) key.text(*information.name);
        key.u32(information.region.has_value()); if (information.region) key.text(*information.region);
        const double minX = static_cast<double>(source.x) * CELL_SIZE - terrainHalo;
        const double minY = static_cast<double>(source.y) * CELL_SIZE - terrainHalo;
        const double maxX = (static_cast<double>(source.x) + 1.0) * CELL_SIZE + terrainHalo;
        const double maxY = (static_cast<double>(source.y) + 1.0) * CELL_SIZE + terrainHalo;
        const double firstX = std::floor(minX / CELL_SIZE), firstY = std::floor(minY / CELL_SIZE);
        const double lastX = std::floor(maxX / CELL_SIZE), lastY = std::floor(maxY / CELL_SIZE);
        if (firstX < std::numeric_limits<int>::min() || firstY < std::numeric_limits<int>::min()
            || lastX >= std::numeric_limits<int>::max() || lastY >= std::numeric_limits<int>::max()
            || (lastX - firstX + 1) * (lastY - firstY + 1) > 81) return {};
        key.u32(static_cast<std::uint32_t>((lastX - firstX + 1) * (lastY - firstY + 1)));
        for (int x = static_cast<int>(firstX); x <= static_cast<int>(lastX); ++x) {
            for (int y = static_cast<int>(firstY); y <= static_cast<int>(lastY); ++y) {
                writeCheckpoint();
                const GridId grid(x, y);
                auto found = terrainIdentities.find(grid);
                if (found == terrainIdentities.end()) found = terrainIdentities.emplace(grid, generation_snapshot::terrainIdentity(fc, grid)).first;
                key.digest(found->second);
                // Conservative CELL-wide dependency lists include neighboring
                // static footprints and overflow blockers before subcell pruning.
                const auto& blockers = getCellInfluencingBlockers(
                    static_cast<float>((static_cast<double>(x) + 0.5) * CELL_SIZE),
                    static_cast<float>((static_cast<double>(y) + 0.5) * CELL_SIZE));
                key.u64(blockers.size());
                for (const auto* blocker : blockers) {
                    auto identity = blockerIdentities.find(blocker);
                    if (identity == blockerIdentities.end()) {
                        Writer data;
                        data.real(blocker->x); data.real(blocker->y); data.real(blocker->radius); data.real(blocker->patchPadding);
                        data.text(blocker->name); data.u32(blocker->smallFlora); data.u32(blocker->staticFootprint);
                        data.real(blocker->footprintPadding); data.u32(static_cast<unsigned>(blocker->architecture));
                        for (const auto component : blocker->transform.linear) data.real(component);
                        data.vector(blocker->transform.translation); data.bounds(blocker->worldBounds); data.bounds(blocker->influenceBounds);
                        data.digest(modelIdentity(blocker->model.get()));
                        Writer fingerprint; fingerprint.digest(data.bytes);
                        identity = blockerIdentities.emplace(blocker, std::move(fingerprint.bytes)).first;
                    }
                    key.digest(identity->second);
                    if (key.bytes.size() > GenerationCache::MaxKeyBytes) return {};
                }
            }
        }
        if (key.bytes.size() > GenerationCache::MaxKeyBytes) return {};
        return key.bytes;
    };
    finishStage("incremental cache preparation");

    std::size_t parallelClearanceBatches = 0, serialClearanceBatches = 0, clearanceWorkItems = 0;
    int cellsProcessed = 0;
    for (const auto &cellCoord: sortedCells) {
        writeCheckpoint();
        // Bound temporary caches to the current source cell and its jitter halo.
        patchShapes.clear();
        clearanceBuckets.clear();
        for (auto& entry : exclusionIndices) entry.second.tileMatches.clear();
        auto cx = cellCoord.x;
        auto cy = cellCoord.y;
        cellsProcessed++;
        int perCellPlacedMeshesCount = 0;
        int excludedDueToHeightBounds = 0;
        int excludedDueToTexture = 0;
        int excludedDueToTextureEdgeFade = 0;
        int excludedDueToLawnmower = 0;
        int excludedDueToAngle = 0;

        ESLandRef land = fc.getLand(cx, cy);
        if (!land) {
            throw std::runtime_error("Internal error: exterior cell list contains a cell with no LAND data at " + std::to_string(cx) + ", " + std::to_string(cy));
        }

        sendStatusUpdate(cellsProcessed / float(cells.size()) * 100, "Processing cell: " + std::to_string(cellCoord.x) + ", " + std::to_string(cellCoord.y));

        if (!land->getLandTextures().has_value()) {
            logger->info("Cell {} didn't have any textures", cellCoord);
            continue;
        }

        const auto& landTex = land->getLandTextures().value();

        ESFileContainer::CellInformation cellInformation = fc.getCellInformation(cx, cy);

        ESFileRef file = fc.getLandFile(cx, cy);
        logCellStart(cellCoord, file, cellInformation.name, cellInformation.region);

        const auto cellKey = makeCellKey(cellCoord);
        if (!cellKey.empty()) {
            if (const auto payload = cellCache.load(cellKey)) {
                // Decode into a private vector first; a malformed entry cannot
                // partially append placements or advance the generation RNG.
                std::vector<ObjectInstance> restored;
                std::optional<boost::mt19937> nextRng;
                try {
                    Reader reader(*payload);
                    auto decodedRng = generation_snapshot::readRng(reader.text(16384));
                    std::array<std::uint32_t, 6> counts{};
                    for (auto& count : counts) count = reader.u32();
                    const auto count = reader.u32();
                    if (count != counts[0] || count > reader.remaining() / 32) throw std::runtime_error("Invalid cached placement count");
                    restored.reserve(count);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        writeCheckpoint();
                        auto name = reader.text();
                        const auto position = reader.vector(), rotation = reader.vector();
                        const auto scale = reader.real();
                        if (name.empty() || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)
                            || !std::isfinite(rotation.x) || !std::isfinite(rotation.y) || !std::isfinite(rotation.z) || !std::isfinite(scale))
                            throw std::runtime_error("Invalid cached placement values");
                        restored.push_back({ObjectId(name), position, rotation, scale});
                    }
                    if (!reader.atEnd()) throw std::runtime_error("Trailing cell cache bytes");
                    nextRng = decodedRng;
                } catch (const std::exception& error) {
                    ++invalidCellPayloads;
                    logger->warn("Discarded invalid cached source cell {}: {}", cellCoord, error.what());
                }
                if (nextRng) {
                    // Mutation happens only after full validation. Allocation
                    // failures here propagate normally, never become a miss.
                    for (const auto& placement : restored) {
                        writeCheckpoint();
                        placedInstances[GridId::fromPosition(placement.position.x, placement.position.y)].push_back(placement);
                    }
                    randomNumberSequence = *nextRng;
                    ++reusedCells;
                    logger->info("Reused unchanged source cell {}: {} placements; full dependency and incoming random-state match", cellCoord, restored.size());
                    continue;
                }
            }
        }
        ++generatedCells;
        Writer cachedPlacements;
        bool recordCheckpoint = !cellKey.empty();

        std::vector<CellTextureLog> textureLogs;
        textureLogs.reserve(16*16);

        struct PendingPlacement {
            const ObjectPlacementPossibility* placement;
            Vector3 pos, rotation;
            float scale, terrainHeight;
            bool patch;
            std::shared_ptr<const SolidModel> model;
            const std::vector<const LawnmowerBlocker*>* blockers;
            bool cut = false;
        };
        std::vector<PendingPlacement> pending;
        pending.reserve(2048);
        auto flushPending = [&] {
            std::vector<std::size_t> workItems;
            workItems.reserve(pending.size());
            std::uint64_t estimatedWork = 0;
            for (std::size_t i = 0; i < pending.size(); ++i) {
                const auto& candidate = pending[i];
                if (!candidate.blockers || candidate.blockers->empty()) continue;
                std::uint64_t cost = 0;
                for (const auto* blocker : *candidate.blockers) {
                    if (blocker->model) cost += std::min<std::size_t>(blocker->model->collisionTriangles.size(), 8192);
                    else if (candidate.placement->solidClearance > 0.0f) cost += 1;
                }
                if (cost != 0) { workItems.push_back(i); estimatedWork += cost; }
            }
            // Small/simple batches are cheaper on the coordinator than waking
            // a pool. Empty-space candidates never become worker tasks.
            const bool parallel = clearanceWorkers.size() > 1 && workItems.size() >= 128 && estimatedWork >= 65536;
            if (!workItems.empty()) { if (parallel) ++parallelClearanceBatches; else ++serialClearanceBatches; }
            clearanceWorkItems += workItems.size();
            clearanceWorkers.run(workItems.size(), [&](std::size_t task) {
                auto& candidate = pending[workItems[task]];
                if (!candidate.blockers || candidate.blockers->empty()) return;
                const auto& pos = candidate.pos;
                const float effectiveScale = std::clamp(candidate.scale, 0.5f, 2.0f);
                const float footprint = (candidate.patch ? configuration.lawnmowerPatchFootprint : configuration.lawnmowerGeneratedFootprint) * effectiveScale;
                SolidBounds bounds{{pos.x - footprint, pos.y - footprint, pos.z}, {pos.x + footprint, pos.y + footprint, pos.z}, true};
                if (candidate.model) {
                    const auto visual = transformSolidBounds(candidate.model->visualBounds, makeSolidTransform(pos, candidate.rotation, effectiveScale));
                    bounds.min.z = visual.min.z;
                    bounds.max.z = visual.max.z;
                }
                const float margin = candidate.placement->solidClearance * effectiveScale;
                candidate.cut = isCutByBlockers(*candidate.blockers, pos.x, pos.y,
                    candidate.patch && configuration.lawnmowerPatches, &bounds, margin, margin > 0.0f, pos.z, candidate.terrainHeight);
            }, parallel);
            // Worker completion order never affects the plugin or the RNG.
            for (const auto& candidate : pending) {
                if (candidate.cut) { ++excludedDueToLawnmower; continue; }
                const auto objectId = getObjectId(meshIdCache, configuration.objectPrefix, *candidate.placement);
                placedInstances[GridId::fromPosition(candidate.pos.x, candidate.pos.y)].push_back(
                    ObjectInstance{.objectId = ObjectId(objectId), .position = candidate.pos, .rotation = candidate.rotation, .scale = candidate.scale});
                if (recordCheckpoint) {
                    cachedPlacements.text(objectId); cachedPlacements.vector(candidate.pos); cachedPlacements.vector(candidate.rotation); cachedPlacements.real(candidate.scale);
                    if (cachedPlacements.bytes.size() + 32768 > GenerationCache::MaxPayloadBytes) {
                        recordCheckpoint = false;
                        cachedPlacements.bytes.clear(); cachedPlacements.bytes.shrink_to_fit();
                    }
                }
                ++perCellPlacedMeshesCount;
            }
            pending.clear();
        };

        //for each tex
        for (int tx = 0; tx < 16; tx++) {
            for (int ty = 0; ty < 16; ty++) {
                writeCheckpoint();

                if (landTex[tx][ty] == 0) continue; //no tex I assume?

                if (!file->getLTexExists(landTex[tx][ty] - 1)) continue; //bad bad bad

                const auto currentTexturePath = file->getLTexPath(landTex[tx][ty] - 1);
                const auto currentTextureId = file->getLTex(landTex[tx][ty] - 1)->getID();

                auto selector = getConfigurationSelector(configuration, cellInformation, currentTexturePath, currentTextureId);
                textureLogs.emplace_back(CellTextureLog{
                    .textureId = currentTextureId,
                    .textureName = currentTexturePath,
                    .selector = selector,
                });

                if (!selector.has_value()) continue; //didn't manage to find a match
                const auto deprecatedIniCat = selector.value().toLegacyCategory();
                const auto& behaviour = configuration.get(selector.value()).value().get();

                if (!behaviour.placeMeshesBehaviour.has_value()) {
                    continue;
                }
                const auto& placeBehaviour = behaviour.placeMeshesBehaviour.value();

                // find the grass mesh if clumped
                auto& placements = placeBehaviour.placements;
                auto clumpedPlacement = Lazy<const ObjectPlacementPossibility*>([this, &placements, &deprecatedIniCat] { return &getPlacement(placements, deprecatedIniCat); });

                auto placeObjectAtCandidate = [&](float posx, float posy, const ObjectPlacementPossibility& placement, const PlaceMeshesBehaviour& activeBehaviour, const PlaceMeshesBehaviour* additionalBanBehaviour = nullptr, bool forPatch = false) {
                    //add a random element
                    auto posRand = placement.positionRandomization;
                    if (!(posRand.max == posRand.min && posRand.max == 0)) {
                        posx += getRandom(posRand.min, posRand.max);
                        posy += getRandom(posRand.min, posRand.max);
                    }

                    if (shouldSkipDueToTextureEdgeFade(fc, activeBehaviour, posx, posy, currentTexturePath, currentTextureId)) {
                        excludedDueToTextureEdgeFade++;
                        return;
                    }

                    if (isPlacedNearExcludedTexture(fc, activeBehaviour, posx, posy) ||
                        (additionalBanBehaviour != nullptr && isPlacedNearExcludedTexture(fc, *additionalBanBehaviour, posx, posy))) {
                        excludedDueToTexture++;
                        return;
                    }

                    if (isCutByLawnmower(posx, posy, forPatch && configuration.lawnmowerPatches)) {
                        excludedDueToLawnmower++;
                        return;
                    }

                    const Vector3 terrainAngle = fc.getAngleAt(posx, posy);
                    auto angle = getAngleFromVertical(Angle::fromRadians(terrainAngle.x), Angle::fromRadians(terrainAngle.y));
                    if (angle > placement.maximumAngle || angle < placement.minimumAngle) {
                        excludedDueToAngle++;
                        return;
                    }

                    Vector3 objectRotation{0, 0, 0};
                    if (placement.alignToNormal) {
                        objectRotation = terrainAngle;
                    }
                    objectRotation.z = getRandom(0, 2 * PI);

                    auto height = fc.getHeightAt(posx, posy);
                    float posZ = height + activeBehaviour.zOffset.value_or(configuration.globalZOffset);
                    if (posZ <= placement.heights.min || posZ >= placement.heights.max) {
                        excludedDueToHeightBounds++;
                        return;
                    }

                    //get the scale of the object
                    float scale;
                    auto scaleRand = placement.scaleRandomization;
                    if (scaleRand.min == scaleRand.max) {
                        scale = scaleRand.max;
                    } else if (scaleRand.min < scaleRand.max) {
                        scale = getRandom(scaleRand.min, scaleRand.max);
                    } else {
                        throw std::runtime_error(
                                "Invalid scale. Min (" + std::to_string(scaleRand.min) +
                                ") was greater than the Max (" + std::to_string(scaleRand.max) + ")"
                        );
                    }

                    Vector3 pos;
                    pos.x = posx;
                    pos.y = posy;
                    pos.z = posZ;

                    const bool checkSolids = configuration.lawnmowerEnabled && (solidAssets || placement.solidClearance > 0.0f);
                    if (checkSolids && !std::isfinite(scale)) throw std::runtime_error("Solid clearance requires a finite generated placement scale");
                    pending.push_back({&placement, pos, objectRotation, scale, height, forPatch,
                        checkSolids ? getPlacementModel(placement) : nullptr,
                        checkSolids ? &getInfluencingBlockers(posx, posy) : nullptr});
                    if (pending.size() >= 2048) flushPending();
                };

                // Sparse tile acceptance is a probability, not a rejection probability.
                // Preserve the historic parent gate for its patches as well.
                if (placeBehaviour.sparseTileChance < 1.0f
                    && getRandom(0.0f, 1.0f) >= placeBehaviour.sparseTileChance) continue;

                // Put normal/base grass down using the parent land-texture iGap.
                // If this point is inside a suppressing patch, leave it empty here;
                // the patch pass below will fill the patch using that patch's own iPatchGap.
                for (int gx = 0; gx < 512; gx += placeBehaviour.gap) {
                    writeCheckpoint();
                    for (int gy = 0; gy < 512; gy += placeBehaviour.gap) {
                        writeCheckpoint();

                        //calc the morrowind pos of the candidate point
                        float posx = tx * 512 + cx * 8192 + gx;
                        float posy = ty * 512 + cy * 8192 + gy;

                        bool suppressBaseHere = false;
                        for (const auto& patch: placeBehaviour.patches) {
                            if (patch.suppressBase && isInsidePatchAt(posx, posy, patch)) {
                                suppressBaseHere = true;
                                break;
                            }
                        }
                        if (suppressBaseHere) {
                            continue;
                        }

                        const PlaceMeshesBehaviour* sourceBehaviour = &placeBehaviour;
                        const PlaceMeshesBehaviour* additionalBanBehaviour = nullptr;
                        const std::vector<ObjectPlacementPossibility>* sourcePlacements = &placements;
                        std::string sourceCategory = deprecatedIniCat;
                        bool useClumpedCurrentPlacement = placeBehaviour.clump;

                        if (auto neighbour = getBlendNeighbourCandidate(configuration, fc, cellInformation, placeBehaviour, posx, posy, currentTexturePath, currentTextureId)) {
                            const float t = std::clamp(neighbour->distanceToEdge / std::max(placeBehaviour.blendNeighborRadius, 0.0001f), 0.0f, 1.0f);
                            const float maxChance = std::clamp(placeBehaviour.blendNeighborChanceMax, 0.0f, 1.0f);
                            const float blendChance = maxChance * (1.0f - smoothStep(t));
                            const int hx = static_cast<int>(std::floor(posx));
                            const int hy = static_cast<int>(std::floor(posy));
                            const float roll = hashUnitFloat("blendNeighbor:" + currentTextureId + ":" + neighbour->texture->getID() + ":" + std::to_string(hx) + ":" + std::to_string(hy));

                            if (roll <= blendChance) {
                                sourceBehaviour = &neighbour->behaviour.get();
                                additionalBanBehaviour = &placeBehaviour;
                                sourcePlacements = &sourceBehaviour->placements;
                                sourceCategory = neighbour->selector.toLegacyCategory();
                                useClumpedCurrentPlacement = false;
                            }
                        }

                        const auto& placement = useClumpedCurrentPlacement ? *clumpedPlacement.get() : getPlacement(*sourcePlacements, sourceCategory);
                        placeObjectAtCandidate(posx, posy, placement, *sourceBehaviour, additionalBanBehaviour);
                    }
                }

                // Put patch/cluster objects down using each patch's own iPatchGap.
                // If iPatchGapN is not defined in the INI, Configuration.cpp defaults it to the parent iGap.
                for (const auto& patch: placeBehaviour.patches) {
                    if (patch.gap <= 0 || patch.cellSize <= 0 || patch.chance <= 0 || patch.placements.empty()) {
                        continue;
                    }

                    if (patch.sparseTileChance < 1.0f
                        && getRandom(0.0f, 1.0f) >= patch.sparseTileChance) continue;

                    const auto patchCategory = deprecatedIniCat + ":patch:" + patch.name;
                    for (int gx = 0; gx < 512; gx += patch.gap) {
                        writeCheckpoint();
                        for (int gy = 0; gy < 512; gy += patch.gap) {
                            writeCheckpoint();

                            //calc the morrowind pos of the candidate point
                            float posx = tx * 512 + cx * 8192 + gx;
                            float posy = ty * 512 + cy * 8192 + gy;

                            if (!isInsidePatchAt(posx, posy, patch)) {
                                continue;
                            }

                            // Patch/cluster flowers are visually wider than a single point and can
                            // otherwise creep into no-grass rings around buildings, rocks, trees,
                            // doors, etc.  Pre-cut patch candidates with an extra padding radius,
                            // then placeObjectAtCandidate() still performs the final exact check
                            // after per-object position randomization.
                            if (configuration.lawnmowerPatches && isCutByLawnmower(posx, posy, true)) {
                                excludedDueToLawnmower++;
                                continue;
                            }

                            const auto& placement = getPlacement(patch.placements, patchCategory);
                            placeObjectAtCandidate(posx, posy, placement, placeBehaviour, nullptr, true);
                        }
                    }
                }

            }
        }

        flushPending();
        if (recordCheckpoint) {
            Writer payload;
            payload.text(generation_snapshot::rngText(randomNumberSequence));
            for (const auto count : {perCellPlacedMeshesCount, excludedDueToHeightBounds, excludedDueToTexture,
                    excludedDueToTextureEdgeFade, excludedDueToLawnmower, excludedDueToAngle}) payload.u32(count);
            payload.u32(perCellPlacedMeshesCount);
            payload.bytes.insert(payload.bytes.end(), cachedPlacements.bytes.begin(), cachedPlacements.bytes.end());
            cellCache.store(cellKey, payload.bytes);
        }
        logCellInformation(textureLogs);
        logger->info(
                "Placed {} objects in this and possibly surrounding cells. {} were excluded due to height bounds, {} because of banned textures, {} by texture edge fade, {} by lawnmower object cutting and {} because of terrain angle",
                perCellPlacedMeshesCount, excludedDueToHeightBounds, excludedDueToTexture, excludedDueToTextureEdgeFade, excludedDueToLawnmower, excludedDueToAngle
        );

    }//	for

    finishStage("candidate generation, clearance and cell cache");
    logger->info("Clearance scheduling: {} final queries; {} parallel batches, {} serial batches (small/cheap work stays serial)",
        clearanceWorkItems, parallelClearanceBatches, serialClearanceBatches);
    const auto& cacheStats = cellCache.statistics();
    logger->info("Incremental generation: {} reused source cells, {} generated; {} misses, {} invalid entries, {} decoded payload failures, {} stored, {} write failures, {} quota skips, {} busy skips",
        reusedCells, generatedCells, cacheStats.misses, cacheStats.invalid, invalidCellPayloads, cacheStats.writes, cacheStats.writeFailures, cacheStats.quotaSkips, cacheStats.busySkips);
    if (configuration.lawnmowerEnabled && configuration.lawnmowerIgnoreOrganicPlants) {
        logger->info("Lawnmower organic-plant exemptions omitted {} cached references from object cutting", ignoredOrganicPlantReferences);
    }
    if (solidAssets) {
        logger->info("Solid clearance used explicit mesh collision for {} cached references; {} eligible references retained legacy fallback. {} distinct configured placements used point/explicit-margin fallback.",
            meshBackedSolidReferences, fallbackSolidReferences, placementFallbacks.size());
        if (configuration.lawnmowerArchitectureClearance)
            logger->info("Architecture clearance: {} explicit collision references, {} visual geometry references, {} generic explicit collision references, {} legacy radius fallbacks.",
                architectureExplicitReferences, architectureVisualReferences, genericExplicitReferences, architectureFallbackReferences);
        if (configuration.lawnmowerStaticFootprint)
            logger->info("Static footprint clearance: {} references using visible surfaces (including explicit collision where available), {} collision-only, {} conservative legacy fallbacks; safety padding={}",
                footprintVisual, footprintExplicit, footprintFallback, configuration.lawnmowerStaticFootprintPadding);
        solidAssets->logSummary();
    }

    esp.header.version = 1.3;
    esp.header.dependencies.clear();
    // A groundcover-only master can still supply a configured ObjectId even
    // though its terrain and references do not belong in the world index.
    // Preserve selected master dependencies and their order; never depend on
    // the output itself or a repair target loaded separately for this run.
    for (const auto& inputPath: mFiles) {
        if (targetPaths.contains(inputPath)) continue;
        std::string extension = inputPath.filename().extension().string();
        boost::algorithm::to_lower(extension);
        if (extension == ".esm") {
            esp.header.dependencies.push_back({
                      .name = inputPath.filename().string(),
                      .size = fs::file_size(inputPath),
            });
        }
    }

    sendStatusUpdate(100, "Writing STAT objects");
    logger->info("Writing STAT objects", mOut.string());

    {
        for (const auto &item: configuration) {
            writeCheckpoint();
            if (!item.second.placeMeshesBehaviour.has_value()) {
                continue;
            }

            auto addStaticForPlacement = [&esp, &meshIdCache, &configuration](const ObjectPlacementPossibility& placement) {
                if (!std::holds_alternative<Mesh>(placement.idOrMesh)) {
                    return;
                }
                auto& mesh = std::get<Mesh>(placement.idOrMesh).get();
                auto id = toMeshId(meshIdCache, configuration.objectPrefix, mesh);
                if (!esp.statics.contains(id)) {
                    esp.addOrReplaceStatic(std::make_unique<Static>(Static(id, mesh)));
                }
            };

            for (const auto& placement: item.second.placeMeshesBehaviour.value().placements) {
                addStaticForPlacement(placement);
            }

            for (const auto& patch: item.second.placeMeshesBehaviour.value().patches) {
                for (const auto& placement: patch.placements) {
                    addStaticForPlacement(placement);
                }
            }
        }
    }

    sendStatusUpdate(0, "Constructing CELL records");
    logger->info("Constructing CELL records");

    int progress = 0;
    for (const auto &cellCoord: sortedCells) {
        writeCheckpoint();
        sendStatusUpdate(static_cast<int>(progress++ * 100 / sortedCells.size()), "Constructing CELL records");

        const auto& cellRecordsItr = placedInstances.find(cellCoord);
        if (cellRecordsItr == placedInstances.end()) {
            continue;
        }

        if (!cellUpdatePredicate(configuration, fc, esp, cellCoord)) {
            logger->info("Skipped creating/updating cell {}", cellCoord);
            continue;
        }
        logger->info("Creating new cell record for {}", cellCoord);

        auto cell = std::make_unique<MutableCell>(MutableCell(cellCoord));


        ESFileContainer::CellInformation cellInformation = fc.getCellInformation(cellCoord.x, cellCoord.y);
        if (cellInformation.name.has_value()) {
            cell->setName(cellInformation.name.value());
        }

        for (const auto& item: cellRecordsItr->second) {
            writeCheckpoint();
            auto& ref = cell->references.emplace_back();
            ref.name = item.objectId.get();
            ref.scale = item.scale;
            ref.position.x = item.position.x;
            ref.position.y = item.position.y;
            ref.position.z = item.position.z;
            ref.position.xrot = item.rotation.x;
            ref.position.yrot = item.rotation.y;
            ref.position.zrot = item.rotation.z;
        }

        esp.addOrReplaceCell(cell);
    }

    finishStage("STAT and CELL assembly");
    sendStatusUpdate(0, fmt::format("Saving plugin file to: {}", mOut.filename().string()));
    logger->info("Saving plugin file to: {}", mOut.string());
    saveTransactionally(mOut, [&](const fs::path& temp) { esp.save(temp); });

    finishStage("transactional plugin save");
    auto now = std::chrono::steady_clock::now();
    long long seconds = std::chrono::duration_cast<std::chrono::seconds>(now - startTime).count();

    logger->info("Generation complete in {} seconds", seconds);
    logger->flush();

    sendSuccess(fmt::format("Generation complete in {} seconds", seconds));
}

Generator::Generator(std::shared_ptr<spdlog::logger> logger,
                     const std::function<void(int, std::string)> sendStatusUpdate,
                     const std::function<void(const std::string& message)> sendSuccess,
                     const std::function<void(const std::exception&)> sendFailure,
                     const fs::path &configurationLocation,
                     const std::vector<fs::path> &files,
                     const fs::path &outputLocation,
                     unsigned randomSeed,
                     const fs::path& openMwConfigPath) : logger(logger),
                                            sendStatusUpdate(sendStatusUpdate),
                                            sendSuccess(sendSuccess),
                                            sendFailure(sendFailure),
                                            mOut(outputLocation),
                                            mIniLoc(configurationLocation),
                                            mFiles(files),
                                            mOpenMwConfigPath(openMwConfigPath),
                                            randomNumberSequence(randomSeed) {
    logger->info("Creating generator with configuration:");
    logger->info("\tconfiguration location={}", configurationLocation.string());
    logger->info("\toutput location={}", outputLocation.string());
    logger->info("\tseed={}", randomSeed);
    if (!mOpenMwConfigPath.empty()) logger->info("\tOpenMW configuration={}", mOpenMwConfigPath.string());
}
