// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "math/Vector3.h"

struct SolidBounds {
    Vector3 min{0, 0, 0};
    Vector3 max{0, 0, 0};
    bool valid = false;
};

struct SolidTriangle {
    Vector3 a;
    Vector3 b;
    Vector3 c;
};

// Column-vector affine transform; linear is stored in row-major order.
// The default is identity. ESM rotations are constructed by the helper below.
struct SolidTransform {
    std::array<double, 9> linear{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vector3 translation{0, 0, 0};
};

struct SolidCollisionPart {
    SolidBounds bounds;
    std::size_t firstTriangle = 0;
    std::size_t triangleCount = 0;
};

// Derived, immutable lookup data. It is deliberately excluded from on-disk
// caches; rebuilding it uses the same validated triangles as an uncached load.
struct SolidAcceleration;

struct SolidModel {
    // Triangles are stored once, in model space after the NIF node transforms.
    std::vector<SolidTriangle> collisionTriangles;
    SolidBounds collisionBounds;
    SolidBounds visualBounds;
    bool hasExplicitCollision = false;
    bool usesVisualFallback = false;
    bool includesVisualSurface = false; // footprint mode may union both sets
    // Animated/billboarded/skinned visual geometry cannot supply a static
    // placement envelope. Its stored-pose bounds are diagnostic only.
    bool visualBoundsReliable = true;
    // Separate parts prevent overlapping collision shells cancelling in the
    // containment test. Callers should treat parsed models as immutable.
    std::vector<SolidCollisionPart> collisionParts;
    std::shared_ptr<const SolidAcceleration> acceleration;
};

// Build once after constructing/deserializing a model, before sharing it with
// readers. Call again after any geometry mutation. Parsed models already have
// this data. A model without it uses the original exhaustive query path.
void buildSolidAcceleration(SolidModel& model);

// A reference's transform and model never change during a generation pass.
// Prepare their inverse and world bounds once instead of per grass placement.
// The model must outlive this value and remain immutable.
struct PreparedSolidReference {
    const SolidModel* model = nullptr;
    SolidTransform transform;
    std::array<double, 9> inverseLinear{};
    SolidBounds worldCollisionBounds;
};
PreparedSolidReference prepareSolidReference(const SolidModel& model, const SolidTransform& transform);

// Bounded, sequential reader for classic NetImmerse 4.0.0.2. Unknown types,
// malformed input, invalid links, unsupported collision animation, and excess
// resource use throw std::runtime_error. No explicit collision is represented
// by hasExplicitCollision=false; it is not proof that the object is empty.
SolidModel parseSolidModel(std::span<const std::uint8_t> bytes, bool allowVisualFallback = false,
                           bool includeVisualWithCollision = false);

// ESM object angles in radians: clockwise Z, then Y, then X, matching OpenMW's
// static-reference convention. The caller supplies the engine-clamped reference
// scale, or the generated object's final scale. Nonfinite/invalid input throws.
SolidTransform makeSolidTransform(Vector3 position, Vector3 rotation, float scale);
Vector3 transformSolidPoint(Vector3 point, const SolidTransform& transform);
SolidBounds transformSolidBounds(const SolidBounds& bounds, const SolidTransform& transform);
bool solidBoundsOverlap(const SolidBounds& a, const SolidBounds& b);

// A small ground-level tolerance also catches foundations just below terrain.
// For a complete building, extend the query to the roof only when the root
// lies within its vertical span; never cut through an unrelated elevated object.
SolidBounds architecturePlacementBounds(SolidBounds placement, const SolidBounds& obstacle,
    float groundZ, bool building);

// Extend a compact root envelope to the top of the static. A root under
// any supported above-ground rock surface is rejected even when the plant
// is shorter than the rock's overhang. Entirely buried surfaces need not cut.
SolidBounds staticFootprintPlacementBounds(SolidBounds placement, const SolidBounds& obstacle,
    float terrainZ, float rootZ);

// Conservative placement envelope versus explicit collision geometry. AABB / 
// triangle separating axes handle surface contact; interior containment also
// rejects a small placement wholly inside a closed collision shell. Queries
// use the full reference transform without copying its model triangles.
// Missing/empty explicit collision or invalid input throws for caller fallback.
bool intersectsSolidModel(const SolidModel& model, const SolidTransform& referenceTransform,
                          const SolidBounds& worldPlacementBounds);
bool intersectsSolidModel(const PreparedSolidReference& reference, const SolidBounds& worldPlacementBounds);

// Exhaustive reference implementation retained for differential regression
// tests and diagnosis. It uses exactly the original narrow-phase operations.
bool intersectsSolidModelUnaccelerated(const SolidModel& model, const SolidTransform& referenceTransform,
                                      const SolidBounds& worldPlacementBounds);
