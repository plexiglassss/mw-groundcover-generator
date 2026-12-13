#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <filesystem>
#include <chrono>
#include <stdexcept>
#include <string>

// This signal deliberately bypasses the existing std::exception wrappers
// for malformed plugins/assets. Only the operation boundary handles it.
struct WriteCancelled {};
class WriteControl {
public:
    enum class State { Running, Pausing, Paused, Stopping, Committing };
    State state() const noexcept { return current.load(); }
    void togglePause() {
        std::lock_guard lock(mutex);
        const auto s = current.load();
        if (s == State::Running) current = State::Pausing;
        else if (s == State::Pausing || s == State::Paused) current = State::Running;
        changed.notify_all();
    }
    void stop() {
        std::lock_guard lock(mutex);
        if (current != State::Committing) current = State::Stopping;
        changed.notify_all();
    }
    void checkpoint() {
        if (current == State::Running) return;
        std::unique_lock lock(mutex);
        awaitRunning(lock);
    }
    void beginCommit() {
        std::unique_lock lock(mutex);
        awaitRunning(lock);
        // No cancellation can be accepted after this linearization point.
        current = State::Committing;
    }
private:
    std::atomic<State> current{State::Running};
    std::mutex mutex;
    std::condition_variable changed;
    void awaitRunning(std::unique_lock<std::mutex>& lock) {
        if (current == State::Pausing) current = State::Paused;
        changed.wait(lock, [&] { return current != State::Paused && current != State::Pausing; });
        if (current == State::Stopping) throw WriteCancelled{};
    }
};
inline thread_local WriteControl* activeWriteControl = nullptr;
class WriteControlScope {
    WriteControl* previous;
public:
    explicit WriteControlScope(WriteControl& control) : previous(activeWriteControl) { activeWriteControl = &control; }
    ~WriteControlScope() { activeWriteControl = previous; }
    WriteControlScope(const WriteControlScope&) = delete;
    WriteControlScope& operator=(const WriteControlScope&) = delete;
};
inline void writeCheckpoint() { if (activeWriteControl) activeWriteControl->checkpoint(); }

// Reserve a private sibling directory so the temp file and destination are
// on the same filesystem. Never truncate or delete the destination first.
template<class Writer>
void saveTransactionally(const std::filesystem::path& output, Writer writer) {
    namespace fs = std::filesystem;
    writeCheckpoint();
    const auto parent = fs::absolute(output).parent_path();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path dir;
    for (unsigned i = 0; i < 100; ++i) {
        const auto candidate = parent / (".mwgc-write-" + std::to_string(stamp) + "-" + std::to_string(i));
        if (fs::create_directory(candidate)) { dir = candidate; break; }
    }
    if (dir.empty()) throw std::runtime_error("Could not reserve temporary output directory");
    struct Cleanup { fs::path dir; ~Cleanup() { std::error_code ec; fs::remove_all(dir, ec); } } cleanup{dir};
    const auto temp = dir / output.filename();
    writer(temp); // must close and validate the file before returning
    if (activeWriteControl) activeWriteControl->beginCommit();
    // std::filesystem::rename has POSIX replacement semantics, including on
    // MSVC. On error the old destination is not explicitly removed.
    fs::rename(temp, output);
}
