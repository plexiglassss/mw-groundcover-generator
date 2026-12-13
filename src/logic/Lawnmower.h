#pragma once

#include <optional>
#include <string>

#include "esp/ContainerMetadata.h"

// Original radius policy, also used unchanged when the optional feature is off.
std::optional<float> getLawnmowerRadiusForRefId(const std::string& refId);

// ID-based tree category for optional tree-only clearance. Skipped objects and
// explicit rock, structure and no-grass IDs retain their legacy policy.
bool isLawnmowerTreeRefId(const std::string& refId);

// Positive solid-rock category for optional mesh clearance. The legacy radius
// tables remain unchanged; previously unmatched rocks use a fallback only when
// mesh clearance is enabled. Existing explicit skips still take precedence.
bool isLawnmowerRockRefId(const std::string& refId);
// Positively identified compact solid STATs. Caller must resolve a STAT record,
// not an NPC, container or door. Model basename can identify mod-renamed rocks.
bool isLawnmowerFootprintStatic(const std::string& refId, const std::string& modelPath);

// Architectural objects use their transformed geometry rather than a circle.
// Keep explicit no-grass markers and legacy skip/vegetation policies intact.
enum class ArchitectureClearance { None, Surface, Building };
ArchitectureClearance getArchitectureClearance(const std::string& refId,
    const std::string& modelPath, bool isDoor = false);
// Generic legacy blockers may use explicit collision only, not arbitrary visible meshes.
bool canUseGenericExplicitClearance(const std::string& refId, const std::string& modelPath);
bool isExplicitNoGrassRefId(const std::string& refId);

// Positive small-vegetation names within the legacy120 category. This is not
// a blanket flora exemption: structures, rocks, no-grass IDs and skips remain
// protected. It can overlap the tree category (for example, parasol bonsai).
bool isLawnmowerSmallFloraRefId(const std::string& refId);

// Safe tree or small-flora IDs whose clearance may optionally shrink with
// reference scale. Does not change the established tree category itself.
bool isLawnmowerVegetationRefId(const std::string& refId);

// Conservative metadata/name policy, not a physical-size or script detector.
bool shouldIgnoreOrganicPlant(const std::string& refId, const ContainerMetadata* metadata);
