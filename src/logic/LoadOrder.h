#ifndef MW_MESH_GEN_LOADORDER_H
#define MW_MESH_GEN_LOADORDER_H

#include <filesystem>
#include <vector>
#include <set>
#include <functional>
#include <memory>
#include <utility>
#include "WorldInputs.h"

namespace fs = std::filesystem;

// A zero total denotes an indeterminate phase such as dependency sorting.
// Import workers may throw from this callback to cancel their private copy.
using LoadOrderProgress = std::function<void(std::size_t, std::size_t, const std::string&)>;

struct Plugin {
    const std::string fileName;
    const bool isEsp;
    const fs::path path;
    const fs::file_time_type lastModified;
    const std::set<std::string> dependencies;
};

class LoadOrder {
    fs::path sourceConfig;
    std::vector<fs::path> groundcoverOnlyFiles;
public:
    // Keep the exact imported configuration with worker clones, so geometry
    // lookup resolves the same resource folders chosen by the user.
    const fs::path& getSourceConfig() const { return sourceConfig; }
    void setSourceConfig(fs::path path) { sourceConfig = std::move(path); }
    const std::vector<fs::path>& getGroundcoverOnlyFiles() const { return groundcoverOnlyFiles; }
    void setGroundcoverOnlyFiles(std::vector<fs::path> paths) { groundcoverOnlyFiles = std::move(paths); }
    WorldInputSelection selectWorldInputs(const std::vector<fs::path>& excludedWorldFiles = {}) const {
        std::vector<fs::path> inputs;
        for (const auto& plugin : get()) inputs.push_back(plugin->path);
        return selectWorldInputFiles(inputs, groundcoverOnlyFiles, excludedWorldFiles);
    }
    virtual ~LoadOrder() { };

    virtual void insert(const std::vector<fs::path>& paths, const LoadOrderProgress& progress = {}) = 0;

    virtual std::unique_ptr<LoadOrder> clone() const = 0;

    virtual void remove(const std::string& fileName) = 0;

    virtual void clear() = 0;

    virtual const std::vector<std::unique_ptr<Plugin>>& get() const  = 0;
};

class LastModifiedLoadOrder : public LoadOrder {
public:
    ~LastModifiedLoadOrder() {}

    void insert(const std::vector<fs::path>& paths, const LoadOrderProgress& progress = {}) override;

    std::unique_ptr<LoadOrder> clone() const override;

    void remove(const std::string& fileName) override;

    void clear() override {
        loadOrder.clear();
    }

    const std::vector<std::unique_ptr<Plugin>>& get() const override {
        return loadOrder;
    }
private:
    std::vector<std::unique_ptr<Plugin>> loadOrder;

    void topologicalSort(const LoadOrderProgress& progress);

    void topologicalSortImpl(
            std::set<std::string>& pluginsAdded,
            std::vector<std::unique_ptr<Plugin>>& inputQueue,
            std::vector<std::unique_ptr<Plugin>>& newLoadOrder,
            std::function<bool(std::unique_ptr<Plugin>&)> predicate,
            const LoadOrderProgress& progress
    );

    std::set<std::string> getDependencies(const fs::path& path);
};

class FixedLoadOrder : public LoadOrder {
public:
    ~FixedLoadOrder() {}

    void insert(const std::vector<fs::path>& paths, const LoadOrderProgress& progress = {}) override;

    std::unique_ptr<LoadOrder> clone() const override;

    void remove(const std::string& fileName) override;

    void clear() override {
        loadOrder.clear();
    }

    const std::vector<std::unique_ptr<Plugin>>& get() const override {
        return loadOrder;
    }
private:
    std::vector<std::unique_ptr<Plugin>> loadOrder;
};

#endif //MW_MESH_GEN_LOADORDER_H
