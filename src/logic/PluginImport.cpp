#include "PluginImport.h"

#include <fstream>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "GameConfiguration.h"

namespace {
void checkCancelled(const PluginImportCallbacks& callbacks) {
    if (callbacks.checkCancelled) callbacks.checkCancelled();
}

void report(const PluginImportCallbacks& callbacks, std::size_t completed, std::size_t total,
    const std::string& message) {
    checkCancelled(callbacks);
    if (callbacks.progress) callbacks.progress(completed, total, message);
}

LoadOrderProgress loadOrderProgress(const PluginImportCallbacks& callbacks) {
    return [callbacks](std::size_t completed, std::size_t total, const std::string& message) {
        report(callbacks, completed, total, message);
    };
}

std::string exceptionMessage(const std::exception& error) {
    std::string result = error.what();
    try {
        std::rethrow_if_nested(error);
    } catch (const std::exception& nested) {
        result += "\n" + exceptionMessage(nested);
    } catch (...) {
        result += "\nUnknown nested error";
    }
    return result;
}
}

struct PluginImportTask::State {
    std::atomic<bool> cancelRequested{false};
    mutable std::mutex mutex;
    PluginImportSnapshot snapshot;
    std::optional<PluginImportResult> result;
};

PluginImportTask::PluginImportTask(Work work) : state(std::make_shared<State>()) {
    worker = std::thread([shared = state, work = std::move(work)]() mutable {
        const auto checkpoint = [shared] {
            if (shared->cancelRequested.load()) throw PluginImportCancelled();
        };
        const PluginImportCallbacks callbacks{
            .progress = [shared, checkpoint](std::size_t completed, std::size_t total, const std::string& message) {
                checkpoint();
                std::lock_guard lock(shared->mutex);
                shared->snapshot.completed = completed;
                shared->snapshot.total = total;
                shared->snapshot.message = message;
            },
            .checkCancelled = checkpoint,
        };
        try {
            checkpoint();
            auto result = work(callbacks);
            checkpoint();
            std::lock_guard lock(shared->mutex);
            shared->snapshot.message = result.message;
            shared->result.emplace(std::move(result));
        } catch (const PluginImportCancelled&) {
            std::lock_guard lock(shared->mutex);
            shared->snapshot.cancelled = true;
            shared->snapshot.message = "Import cancelled";
        } catch (const std::exception& error) {
            std::lock_guard lock(shared->mutex);
            shared->snapshot.error = exceptionMessage(error);
        } catch (...) {
            std::lock_guard lock(shared->mutex);
            shared->snapshot.error = "Unknown error while importing plugins";
        }
        std::lock_guard lock(shared->mutex);
        shared->snapshot.finished = true;
    });
}

PluginImportTask::~PluginImportTask() {
    cancel();
    if (!worker.joinable()) return;
    if (snapshot().finished) worker.join();
    else worker.detach(); // Shared plain state owns everything the read-only worker still needs.
}

PluginImportSnapshot PluginImportTask::snapshot() const {
    std::lock_guard lock(state->mutex);
    return state->snapshot;
}

void PluginImportTask::cancel() {
    state->cancelRequested.store(true);
}

std::optional<PluginImportResult> PluginImportTask::takeResult() {
    if (!snapshot().finished) return std::nullopt;
    if (worker.joinable()) worker.join();
    std::lock_guard lock(state->mutex);
    if (state->cancelRequested.load() || state->snapshot.cancelled || !state->snapshot.error.empty()) {
        state->result.reset();
        return std::nullopt;
    }
    auto result = std::move(state->result);
    state->result.reset();
    return result;
}

PluginImportResult prepareOpenMwImport(const std::filesystem::path& configPath,
    const PluginImportCallbacks& callbacks) {
    auto path = configPath;
    if (path.empty()) {
        report(callbacks, 0, 0, "Finding the OpenMW configuration");
        path = getOpenMwCfgPath();
        checkCancelled(callbacks);
        if (path.empty()) {
            PluginImportResult result;
            result.requestConfig = ImportConfigSelection::OpenMW;
            result.message = "Choose your OpenMW configuration";
            return result;
        }
    }

    report(callbacks, 0, 0, "Reading OpenMW configuration: " + path.filename().string());
    // The existing parser silently returns an empty config on open failure.
    // Detect that case before preparing a replacement for the visible list.
    std::ifstream probe(path);
    if (!std::filesystem::is_regular_file(path) || !probe)
        throw std::runtime_error("Could not read the OpenMW configuration: " + path.string());
    probe.close();
    const auto config = loadOpenMwCfg(path);
    checkCancelled(callbacks);

    std::vector<std::string> plugins(config.content);
    plugins.insert(plugins.end(), config.groundCover.begin(), config.groundCover.end());
    std::vector<std::filesystem::path> paths;
    // Preserve resolveOpenMwPluginPaths semantics: content before groundcover,
    // later data directories win, and unresolved names are skipped. Checkpoints
    // keep cancellation responsive without changing resolution or filtering.
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        report(callbacks, i, plugins.size(), "Resolving plugin paths: " + plugins[i]);
        for (auto data = config.data.rbegin(); data != config.data.rend(); ++data) {
            checkCancelled(callbacks);
            const auto candidate = *data / plugins[i];
            if (std::filesystem::exists(candidate)) {
                paths.push_back(candidate);
                break;
            }
        }
        report(callbacks, i + 1, plugins.size(), "Resolving plugin paths: " + plugins[i]);
    }
    paths = filterSupportedPlugins(paths);
    report(callbacks, 0, paths.size(), "Reading imported plugin details");
    auto order = std::make_unique<FixedLoadOrder>();
    order->setSourceConfig(std::filesystem::absolute(path));
    order->insert(paths, loadOrderProgress(callbacks));
    checkCancelled(callbacks);
    PluginImportResult result;
    result.message = "Imported " + std::to_string(order->get().size()) + " plugins from OpenMW";
    result.loadOrder = std::move(order);
    result.allowManualAdd = false;
    return result;
}

PluginImportResult prepareMorrowindImport(const std::filesystem::path& directory,
    const PluginImportCallbacks& callbacks) {
    report(callbacks, 0, 0, "Reading Morrowind.ini");
    if (directory.empty() || !std::filesystem::exists(directory)) {
        PluginImportResult result;
        result.requestConfig = ImportConfigSelection::Morrowind;
        result.message = "Choose your Morrowind installation";
        return result;
    }
    const auto plugins = loadMwIni(directory / "Morrowind.ini");
    std::vector<std::filesystem::path> paths;
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        report(callbacks, i, plugins.size(), "Checking Morrowind plugins: " + plugins[i]);
        const auto path = directory / "Data Files" / plugins[i];
        if (!std::filesystem::exists(path))
            throw std::runtime_error(plugins[i] + " was referenced in Morrowind.ini but does not exist at: " + path.string());
        paths.push_back(path);
        report(callbacks, i + 1, plugins.size(), "Checking Morrowind plugins: " + plugins[i]);
    }
    auto order = std::make_unique<LastModifiedLoadOrder>();
    order->insert(paths, loadOrderProgress(callbacks));
    checkCancelled(callbacks);
    PluginImportResult result;
    result.message = "Imported " + std::to_string(order->get().size()) + " plugins from Morrowind.ini";
    result.loadOrder = std::move(order);
    return result;
}

PluginImportResult preparePluginAddition(std::unique_ptr<LoadOrder> loadOrder,
    const std::vector<std::filesystem::path>& paths, const PluginImportCallbacks& callbacks) {
    if (!loadOrder) throw std::runtime_error("No load order is available for adding plugins");
    report(callbacks, 0, paths.size(), "Reading selected plugins");
    loadOrder->insert(paths, loadOrderProgress(callbacks));
    checkCancelled(callbacks);
    PluginImportResult result;
    result.message = "Plugin list ready: " + std::to_string(loadOrder->get().size()) + " plugins";
    result.loadOrder = std::move(loadOrder);
    return result;
}
