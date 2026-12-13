#pragma once

#include <atomic>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "LoadOrder.h"

struct PluginImportCallbacks {
    LoadOrderProgress progress;
    std::function<void()> checkCancelled;
};

class PluginImportCancelled : public std::exception {
public:
    const char* what() const noexcept override { return "Import cancelled"; }
};

enum class ImportConfigSelection { None, OpenMW, Morrowind };

struct PluginImportResult {
    std::unique_ptr<LoadOrder> loadOrder;
    bool allowManualAdd = true;
    ImportConfigSelection requestConfig = ImportConfigSelection::None;
    std::string message;
};

struct PluginImportSnapshot {
    bool finished = false;
    bool cancelled = false;
    std::size_t completed = 0;
    std::size_t total = 0; // No total means an indeterminate phase, not zero work.
    std::string message;
    std::string error;
};

// Workers own all their inputs and publish plain data only. Destroying a task
// requests cancellation; unfinished read-only work may outlive the GUI through
// its shared state, without ever posting to or dereferencing a window.
class PluginImportTask {
public:
    using Work = std::function<PluginImportResult(const PluginImportCallbacks&)>;

    explicit PluginImportTask(Work work);
    ~PluginImportTask();
    PluginImportTask(const PluginImportTask&) = delete;
    PluginImportTask& operator=(const PluginImportTask&) = delete;

    PluginImportSnapshot snapshot() const;
    void cancel();
    // Nonblocking until finished; joins only after all import work has ended.
    // Returns no result for unfinished, failed or cancelled work.
    std::optional<PluginImportResult> takeResult();

private:
    struct State;
    std::shared_ptr<State> state;
    std::thread worker;
};

PluginImportResult prepareOpenMwImport(const std::filesystem::path& configPath,
    const PluginImportCallbacks& callbacks);
PluginImportResult prepareMorrowindImport(const std::filesystem::path& directory,
    const PluginImportCallbacks& callbacks);
PluginImportResult preparePluginAddition(std::unique_ptr<LoadOrder> loadOrder,
    const std::vector<std::filesystem::path>& paths, const PluginImportCallbacks& callbacks);
