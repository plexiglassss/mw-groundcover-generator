#include "logic/WriteControl.h"
// SPDX-License-Identifier: MIT
#include "SolidAssets.h"
#include "SolidModelCache.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "GameConfiguration.h"

namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t maxModelBytes = 128ull * 1024 * 1024;
constexpr std::uint64_t maxDirectoryBytes = 128ull * 1024 * 1024;

std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}
std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// OpenMW configuration files and resource names are UTF-8. On Windows,
// std::filesystem::path::string() converts through the active ANSI code page
// and throws for characters such as curly apostrophes and en/em dashes.
// Keep every path boundary explicitly UTF-8 instead.
std::string pathUtf8(const fs::path& path) {
#if defined(_WIN32)
    const auto value = path.u8string();
    return std::string(reinterpret_cast<const char*>(value.data()), value.size());
#else
    return path.string();
#endif
}

fs::path pathFromUtf8(std::string_view value) {
#if defined(_WIN32)
    const auto* first = reinterpret_cast<const char8_t*>(value.data());
    return fs::path(std::u8string(first, first + value.size()));
#else
    return fs::path(value);
#endif
}

// Resource names are relative to a data directory, never filesystem paths.
std::optional<std::string> resourceName(std::string name, bool model) {
    if (name.empty() || name.size() > 4096 || name.find('\0') != std::string::npos) return std::nullopt;
    std::replace(name.begin(), name.end(), '\\', '/');
    name = lower(name);
    if (name.front() == '/' || name.find(':') != std::string::npos) return std::nullopt;
    std::string normalized;
    std::istringstream input(name);
    std::string part;
    while (std::getline(input, part, '/')) {
        if (part == "..") return std::nullopt;
        if (part.empty() || part == ".") continue;
        if (!normalized.empty()) normalized += '/';
        normalized += part;
    }
    if (normalized.empty()) return std::nullopt;
    if (model && normalized.rfind("meshes/", 0) != 0) normalized = "meshes/" + normalized;
    if (model && !normalized.ends_with(".nif")) return std::nullopt;
    return normalized;
}

std::string pathValue(const std::string& raw) {
    if (raw.empty()) throw std::runtime_error("Empty OpenMW resource path");
    if (raw.front() != '"') return raw;
    std::istringstream input(raw);
    std::string value;
    input >> std::quoted(value, '"', '&');
    if (!input) throw std::runtime_error("Invalid quoted OpenMW resource path: " + raw);
    input >> std::ws;
    if (!input.eof()) throw std::runtime_error("Unexpected text after OpenMW resource path: " + raw);
    if (value.empty()) throw std::runtime_error("Empty OpenMW resource path");
    return value;
}

fs::path resolvedPath(const std::string& raw, const fs::path& base) {
    auto text = pathValue(raw);
    if (text.front() == '?')
        throw std::runtime_error("Solid clearance cannot resolve the engine-specific OpenMW path token in "
            + text + ". Use an explicit resource path in the selected configuration.");
    if (text.find('\0') != std::string::npos) throw std::runtime_error("NUL in OpenMW resource path");
    fs::path path = pathFromUtf8(text);
    if (path.is_relative()) path = base / path;
    // Preserve path spelling: OpenMW deduplicates loose directories by path
    // value, and distinct symlink/../aliases can deliberately set precedence.
    return fs::absolute(path);
}

struct ResourceConfig {
    std::vector<fs::path> data;
    std::vector<std::string> archives;
    fs::path localData;
    std::set<fs::path> visited;
};

void readConfig(const fs::path& path, ResourceConfig& result, unsigned depth) {
    if (depth > 64 || result.visited.size() >= 256)
        throw std::runtime_error("OpenMW resource configuration chain is too large");
    const auto identity = fs::absolute(path);
    if (!result.visited.insert(identity).second) return;
    std::ifstream input(path);
    if (!input || !fs::is_regular_file(path))
        throw std::runtime_error("Could not read OpenMW configuration for solid clearance: " + pathUtf8(path));
    std::vector<std::pair<std::string, std::string>> entries;
    std::set<std::string> replacements;
    std::string line, section;
    std::size_t lineNumber = 0;
    while (std::getline(input, line)) {
        if (++lineNumber > 1000000 || line.size() > 1024 * 1024)
            throw std::runtime_error("OpenMW resource configuration exceeds size limits: " + pathUtf8(path));
        if (lineNumber == 1 && line.rfind("\xef\xbb\xbf", 0) == 0) line.erase(0, 3);
        line = trim(line);
        if (line.empty() || line.front() == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        const auto equals = line.find('=');
        if (equals == std::string::npos)
            throw std::runtime_error("Invalid OpenMW configuration line " + std::to_string(lineNumber) + " in " + pathUtf8(path));
        if (!section.empty()) continue;
        auto key = trim(line.substr(0, equals));
        auto value = trim(line.substr(equals + 1));
        if (key == "replace") {
            if (value == "config") throw std::runtime_error("Solid clearance does not support replace=config; select a configuration with explicit data and archive entries.");
            replacements.insert(value);
        } else if (key == "data" || key == "data-local" || key == "fallback-archive" || key == "config") {
            entries.emplace_back(std::move(key), std::move(value));
        }
    }
    if (input.bad()) throw std::runtime_error("Failed reading OpenMW configuration: " + pathUtf8(path));
    if (replacements.contains("data")) result.data.clear();
    if (replacements.contains("fallback-archive")) result.archives.clear();
    if (replacements.contains("data-local")) result.localData.clear();
    std::vector<fs::path> additional;
    for (const auto& [key, value] : entries) {
        if (key == "data") result.data.push_back(resolvedPath(value, path.parent_path()));
        else if (key == "data-local") result.localData = resolvedPath(value, path.parent_path());
        else if (key == "config") additional.push_back(resolvedPath(value, path.parent_path()) / "openmw.cfg");
        else {
            const auto name = resourceName(pathValue(value), false);
            if (!name || name->find('/') != std::string::npos)
                throw std::runtime_error("Invalid OpenMW fallback archive filename: " + value);
            result.archives.push_back(*name);
        }
    }
    if (result.data.size() > 20000 || result.archives.size() > 4096)
        throw std::runtime_error("OpenMW resource configuration exceeds directory/archive limits");
    // OpenMW visits additional config directories in listed order, including
    // each directory's own additions before the next sibling.
    for (const auto& child : additional) readConfig(child, result, depth + 1);
}

std::uint32_t u32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8)
        | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

std::vector<std::uint8_t> readBytes(const fs::path& path, std::uint64_t offset, std::uint64_t length,
                                  std::uint64_t limit = maxModelBytes) {
    if (length > limit || length > std::numeric_limits<std::size_t>::max())
        throw std::runtime_error("Resource exceeds the solid-clearance size limit: " + pathUtf8(path));
    const auto size = fs::file_size(path);
    if (offset > size || length > size - offset || offset > std::uint64_t(std::numeric_limits<std::streamoff>::max()))
        throw std::runtime_error("Invalid resource byte range: " + pathUtf8(path));
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not open resource: " + pathUtf8(path));
    input.seekg(static_cast<std::streamoff>(offset));
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    if (length && !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(length)))
        throw std::runtime_error("Could not read complete resource: " + pathUtf8(path));
    return bytes;
}

struct ArchiveEntry {
    fs::path archive;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};
}

struct SolidAssets::Impl {
    fs::path configuration;
    std::shared_ptr<spdlog::logger> logger;
    Status status;
    std::vector<fs::path> data;
    std::vector<fs::path> archiveData;
    std::map<std::string, ArchiveEntry> archives;
    std::map<fs::path, std::map<std::string, fs::path>> directories;
    std::map<std::string, std::shared_ptr<const SolidModel>> models;
    std::map<std::string, std::shared_ptr<const SolidModel>> architectureModels;
    std::map<std::string, std::shared_ptr<const SolidModel>> footprintModels;
    std::map<std::string, std::string> providers;
    std::map<std::string, std::string> sourceFingerprints;
    fs::path cacheDirectory;
    solid_model_cache::Stats cacheStats;
    std::size_t loaded = 0, failed = 0, archiveCount = 0;

    const std::map<std::string, fs::path>& directory(const fs::path& path) {
        const auto found = directories.find(path);
        if (found != directories.end()) return found->second;
        std::map<std::string, fs::path> index;
        std::error_code error;
        if (fs::is_directory(path, error)) {
            auto iterator = fs::directory_iterator(path, error);
            if (error) {
                throw std::runtime_error("Could not enumerate resource directory: " + pathUtf8(path)
                    + ": " + error.message());
            }
            for (const auto& entry : iterator) {
                writeCheckpoint();
                if (index.size() > 1000000)
                    throw std::runtime_error("Resource directory exceeds entry limit: " + pathUtf8(path));
                const auto key = lower(pathUtf8(entry.path().filename()));
                if (!index.emplace(key, entry.path()).second)
                    throw std::runtime_error("Ambiguous resource filenames differing only by case in " + pathUtf8(path));
            }
        } else if (error) {
            throw std::runtime_error("Could not inspect resource directory: " + pathUtf8(path)
                + ": " + error.message());
        }
        return directories.emplace(path, std::move(index)).first->second;
    }

    std::optional<fs::path> findIn(const fs::path& root, const std::string& resource) {
        fs::path current = root;
        std::istringstream parts(resource);
        std::string part;
        while (std::getline(parts, part, '/')) {
            const auto& entries = directory(current);
            const auto entry = entries.find(part);
            if (entry == entries.end()) return std::nullopt;
            current = entry->second;
        }
        if (fs::is_regular_file(current)) return current;
        return std::nullopt;
    }

    std::optional<fs::path> findInRoots(const std::string& resource, const std::vector<fs::path>& roots) {
        for (auto root = roots.rbegin(); root != roots.rend(); ++root)
            if (auto path = findIn(*root, resource)) return path;
        return std::nullopt;
    }

    std::optional<fs::path> findLoose(const std::string& resource) { return findInRoots(resource, data); }

    void indexArchive(const fs::path& path) {
        const auto size = fs::file_size(path);
        const auto header = readBytes(path, 0, 12);
        if (u32(header.data()) != 0x100)
            throw std::runtime_error("Unsupported BSA format for solid clearance (classic Morrowind BSA required): " + pathUtf8(path));
        const std::uint64_t directorySize = u32(header.data() + 4);
        const std::uint64_t count = u32(header.data() + 8);
        if (count > 2000000 || directorySize > maxDirectoryBytes || directorySize < count * 12)
            throw std::runtime_error("Invalid BSA directory sizes: " + pathUtf8(path));
        const auto dataStart = 12 + directorySize + count * 8;
        if (dataStart > size) throw std::runtime_error("Truncated BSA directory: " + pathUtf8(path));
        const auto directoryBytes = readBytes(path, 12, directorySize, maxDirectoryBytes);
        const auto nameStart = count * 12;
        const auto nameSize = directorySize - nameStart;
        std::set<std::string> archiveNames;
        for (std::uint64_t i = 0; i < count; ++i) {
            writeCheckpoint();
            const std::uint64_t length = u32(directoryBytes.data() + i * 8);
            const std::uint64_t relative = u32(directoryBytes.data() + i * 8 + 4);
            const std::uint64_t nameOffset = u32(directoryBytes.data() + count * 8 + i * 4);
            if (nameOffset >= nameSize || relative > size - dataStart || length > size - dataStart - relative)
                throw std::runtime_error("Invalid BSA file entry: " + pathUtf8(path));
            const auto start = directoryBytes.begin() + static_cast<std::ptrdiff_t>(nameStart + nameOffset);
            const auto end = std::find(start, directoryBytes.end(), std::uint8_t(0));
            if (end == directoryBytes.end() || end - start > 4096)
                throw std::runtime_error("Invalid BSA filename: " + pathUtf8(path));
            const auto name = resourceName(std::string(start, end), false);
            if (!name) throw std::runtime_error("Invalid relative BSA filename: " + pathUtf8(path));
            if (name->rfind("meshes/", 0) != 0 || !name->ends_with(".nif")) continue;
            if (!archiveNames.insert(*name).second)
                throw std::runtime_error("Ambiguous duplicate BSA model: " + *name + " in " + pathUtf8(path));
            // Archives are visited in configuration order; later archives win.
            archives.insert_or_assign(*name, ArchiveEntry{path, dataStart + relative, length});
        }
        ++archiveCount;
    }
};

SolidAssets::SolidAssets(const std::filesystem::path& configPath,
    std::shared_ptr<spdlog::logger> logger, Status status) : impl(std::make_unique<Impl>()) {
    impl->logger = std::move(logger);
    impl->status = std::move(status);
    // An unavailable cache must never make valid game assets unavailable.
    try { impl->cacheDirectory = solid_model_cache::defaultDirectory(); }
    catch (const std::exception&) { impl->cacheDirectory.clear(); }
    auto selected = configPath.empty() ? getOpenMwCfgPath() : configPath;
    if (selected.empty()) throw std::runtime_error("Model-based solid clearance requires openmw.cfg. Import from OpenMW, or set sLawnmowerOpenMWConfig in the generation INI.");
    impl->configuration = fs::absolute(selected);
    if (impl->status) impl->status(0, "Reading OpenMW resources for solid clearance");
    ResourceConfig config;
    readConfig(impl->configuration, config, 0);
    if (!config.localData.empty()) config.data.push_back(config.localData);
    std::set<fs::path> seen;
    for (const auto& path : config.data) {
        writeCheckpoint();
        std::error_code error;
        if (fs::is_directory(path, error)) {
            // Archive filenames resolve against the original ordered list;
            // loose archives are then registered once per exact directory.
            impl->archiveData.push_back(path);
            if (seen.insert(path).second) impl->data.push_back(path);
        } else {
            if (error && error != std::errc::no_such_file_or_directory)
                throw std::runtime_error("Could not inspect OpenMW data directory: " + pathUtf8(path)
                    + ": " + error.message());
            if (impl->logger) impl->logger->warn("Solid clearance: missing data directory skipped: {}", pathUtf8(path));
        }
    }
    if (impl->data.empty()) throw std::runtime_error("No readable data directories in OpenMW configuration: " + pathUtf8(impl->configuration));
    for (std::size_t i = 0; i < config.archives.size(); ++i) {
        writeCheckpoint();
        if (impl->status) impl->status(static_cast<int>(100 * i / config.archives.size()),
            "Indexing solid-clearance archive: " + config.archives[i]);
        const auto archive = impl->findInRoots(config.archives[i], impl->archiveData);
        if (!archive) throw std::runtime_error("OpenMW fallback archive could not be resolved for solid clearance: " + config.archives[i]);
        impl->indexArchive(*archive);
    }
    if (impl->logger) impl->logger->info("Solid clearance resources: config={}, {} data directories, {} archives, {} archived models",
        pathUtf8(impl->configuration), impl->data.size(), impl->archiveCount, impl->archives.size());
    if (impl->status) impl->status(100, "OpenMW resources ready for solid clearance");
}

SolidAssets::~SolidAssets() = default;

std::shared_ptr<const SolidModel> SolidAssets::get(const std::string& modelPath, bool allowVisualFallback, bool includeVisualWithCollision) {
    const auto normalized = resourceName(modelPath, true);
    const auto key = normalized.value_or("<invalid>:" + modelPath);
    auto& cache = includeVisualWithCollision ? impl->footprintModels :
        (allowVisualFallback ? impl->architectureModels : impl->models);
    const auto cached = cache.find(key);
    if (cached != cache.end()) { ++impl->cacheStats.memoryHits; return cached->second; }
    // Reuse an existing explicit collision model without duplicating geometry.
    if (allowVisualFallback && !includeVisualWithCollision) {
        const auto explicitModel = impl->models.find(key);
        if (explicitModel != impl->models.end() && explicitModel->second &&
            explicitModel->second->hasExplicitCollision && !explicitModel->second->collisionTriangles.empty()) {
            ++impl->cacheStats.memoryHits;
            cache.emplace(key, explicitModel->second);
            return explicitModel->second;
        }
    }
    try {
        if (!normalized) throw std::runtime_error("Invalid relative NIF resource name");
        std::vector<std::uint8_t> bytes;
        if (const auto path = impl->findLoose(*normalized)) {
            impl->providers[key] = pathUtf8(*path);
            bytes = readBytes(*path, 0, fs::file_size(*path));
        } else {
            const auto found = impl->archives.find(*normalized);
            if (found == impl->archives.end()) throw std::runtime_error("Model not found in selected OpenMW resources");
            const auto& entry = found->second;
            impl->providers[key] = pathUtf8(entry.archive) + "::" + *normalized;
            bytes = readBytes(entry.archive, entry.offset, entry.size);
        }
        impl->sourceFingerprints[key] = solid_model_cache::sourceFingerprint(bytes);
        const auto parseMode = solid_model_cache::mode(allowVisualFallback, includeVisualWithCollision);
        auto stored = solid_model_cache::read(impl->cacheDirectory, bytes, parseMode, impl->cacheStats);
        std::shared_ptr<SolidModel> model;
        if (stored) model = std::make_shared<SolidModel>(std::move(*stored));
        else {
            model = std::make_shared<SolidModel>(parseSolidModel(bytes, allowVisualFallback, includeVisualWithCollision));
            ++impl->cacheStats.parsed;
            solid_model_cache::write(impl->cacheDirectory, bytes, parseMode, *model, impl->cacheStats);
        }
        ++impl->loaded;
        if (impl->logger) impl->logger->info("Solid clearance model: {} from {} ({} geometry triangles; visual fallback={}; visual bounds reliable={})",
            *normalized, impl->providers[key], model->collisionTriangles.size(), model->usesVisualFallback, model->visualBoundsReliable);
        cache.emplace(key, model);
        return model;
    } catch (const std::exception& error) {
        ++impl->failed;
        if (impl->logger) impl->logger->warn("Solid clearance model unavailable: {} [{}]. Radius/point fallback required. {}",
            modelPath, impl->providers.contains(key) ? impl->providers.at(key) : "no resolved provider", error.what());
        cache.emplace(key, nullptr);
        return nullptr;
    }
}

std::string SolidAssets::providerFor(const std::string& modelPath) const {
    const auto normalized = resourceName(modelPath, true);
    if (!normalized) return {};
    const auto found = impl->providers.find(*normalized);
    return found == impl->providers.end() ? std::string() : found->second;
}

const std::filesystem::path& SolidAssets::configurationPath() const { return impl->configuration; }

void SolidAssets::logSummary() const {
    if (impl->logger) impl->logger->info("Solid clearance model summary: {} available, {} unavailable; {} parsed, {} persistent cache hits, {} memory hits; {} cache misses ({} invalid), {} cache writes ({} failed); config={}",
        impl->loaded, impl->failed, impl->cacheStats.parsed, impl->cacheStats.persistentHits,
        impl->cacheStats.memoryHits, impl->cacheStats.persistentMisses, impl->cacheStats.invalidEntries,
        impl->cacheStats.writes, impl->cacheStats.writeFailures, pathUtf8(impl->configuration));
}

SolidAssetCacheStats SolidAssets::cacheStatistics() const {
    const auto& s = impl->cacheStats;
    return {s.memoryHits, s.persistentHits, s.persistentMisses, s.invalidEntries, s.writes, s.writeFailures, s.parsed};
}
const std::filesystem::path& SolidAssets::cacheDirectory() const { return impl->cacheDirectory; }
std::string SolidAssets::sourceFingerprintFor(const std::string& modelPath) const {
    const auto normalized = resourceName(modelPath, true);
    if (!normalized) return {};
    const auto found = impl->sourceFingerprints.find(*normalized);
    return found == impl->sourceFingerprints.end() ? std::string() : found->second;
}
