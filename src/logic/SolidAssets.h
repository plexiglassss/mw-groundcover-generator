#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "spdlog/spdlog.h"
#include "SolidGeometry.h"

struct SolidAssetCacheStats {
    std::size_t memoryHits = 0, persistentHits = 0, persistentMisses = 0;
    std::size_t invalidEntries = 0, writes = 0, writeFailures = 0, parsed = 0;
};

// Read-only model lookup using the selected OpenMW configuration. Loose files
// override archives, later data directories and archive entries take priority.
// Unsupported or missing models return nullptr and are diagnosed once.
class SolidAssets {
public:
    using Status = std::function<void(int, const std::string&)>;
    SolidAssets(const std::filesystem::path& configPath,
        std::shared_ptr<spdlog::logger> logger, Status status = {});
    ~SolidAssets();
    SolidAssets(const SolidAssets&) = delete;
    SolidAssets& operator=(const SolidAssets&) = delete;

    std::shared_ptr<const SolidModel> get(const std::string& modelPath, bool allowVisualFallback = false,
                                          bool includeVisualWithCollision = false);
    std::string providerFor(const std::string& modelPath) const;
    const std::filesystem::path& configurationPath() const;
    void logSummary() const;
    SolidAssetCacheStats cacheStatistics() const;
    const std::filesystem::path& cacheDirectory() const;
    // Signature of the exact resolved NIF bytes. Empty means no bytes were
    // resolved yet. This includes neither provider precedence nor parser mode;
    // callers using it for other caches must bind those dependencies too.
    std::string sourceFingerprintFor(const std::string& modelPath) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
