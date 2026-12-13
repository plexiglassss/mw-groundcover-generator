#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "GameConfiguration.h"

struct OpenMwPluginInputs {
    // The complete imported list remains available for selecting repair targets.
    std::vector<std::filesystem::path> allFiles;
    std::vector<std::filesystem::path> groundcoverOnlyFiles;
};

using PluginResolutionProgress = std::function<void(std::size_t, std::size_t, const std::string&)>;

// Resolves each configured resource name once, with the same later-data-root
// precedence as the existing resolver. Content membership wins over groundcover.
OpenMwPluginInputs resolveOpenMwPluginInputs(const OpenMwConfig& config,
    const PluginResolutionProgress& progress = {}, const std::function<void()>& checkpoint = {});

struct WorldInputSelection {
    std::vector<std::filesystem::path> worldFiles;
    // These may supply configured placement ObjectId definitions through a
    // separate metadata-only reader. Never merge them into world blocker data.
    std::vector<std::filesystem::path> placementMetadataFiles;
    std::vector<std::filesystem::path> excludedGroundcover;
    std::vector<std::filesystem::path> excludedOutputOrTarget;
};

// Preserve the caller's order and explicit world-file choices. Only resolved
// groundcover-only providers and exact output/target identities are excluded.
WorldInputSelection selectWorldInputFiles(const std::vector<std::filesystem::path>& inputs,
    const OpenMwConfig* config = nullptr,
    const std::vector<std::filesystem::path>& excludedWorldFiles = {});

// Importers can retain the resolved roles and avoid resolving the same config
// again when selecting inputs for Fix or constructing an operation snapshot.
WorldInputSelection selectWorldInputFiles(const std::vector<std::filesystem::path>& inputs,
    const std::vector<std::filesystem::path>& groundcoverOnlyProviders,
    const std::vector<std::filesystem::path>& excludedWorldFiles = {});
