#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "WriteControl.h"

// Only pure, final clearance work runs here. Candidate generation and the RNG
// stay on the coordinator, and accepted results are consumed in source order.
class ParallelWork {
public:
    static unsigned defaultWorkers() {
        const unsigned hardware = std::thread::hardware_concurrency();
        unsigned count = std::min(8u, hardware > 2 ? hardware - 2 : 1u);
        if (const char* value = std::getenv("MWGC_WORKERS")) {
            char* end = nullptr;
            const auto parsed = std::strtoul(value, &end, 10);
            if (end != value && *end == '\0' && parsed >= 1 && parsed <= 32)
                count = static_cast<unsigned>(parsed);
        }
        return count;
    }

    explicit ParallelWork(unsigned count = defaultWorkers()) : workerCount(std::max(1u, count)) {
        if (workerCount == 1) return;
        try {
            for (unsigned i = 0; i < workerCount; ++i) workers.emplace_back([this] { workerLoop(); });
        } catch (...) {
            finish();
            throw;
        }
    }
    ~ParallelWork() { finish(); }
    ParallelWork(const ParallelWork&) = delete;
    ParallelWork& operator=(const ParallelWork&) = delete;
    unsigned size() const { return workerCount; }

    template<class Function> void run(std::size_t count, Function function, bool allowParallel = true) {
        if (count == 0) return;
        if (workers.empty() || count < 128 || !allowParallel) {
            for (std::size_t i = 0; i < count; ++i) { writeCheckpoint(); function(i); }
            return;
        }
        std::unique_lock lock(mutex);
        task = std::move(function);
        taskCount = count;
        next = 0;
        failed = false;
        failure = nullptr;
        control = activeWriteControl;
        remaining = workers.size();
        ++epoch;
        ready.notify_all();
        done.wait(lock, [&] { return remaining == 0; });
        task = {};
        if (failure) std::rethrow_exception(failure);
    }

private:
    const unsigned workerCount;
    std::vector<std::thread> workers;
    std::mutex mutex;
    std::condition_variable ready, done;
    bool stopping = false;
    std::size_t epoch = 0, remaining = 0, taskCount = 0;
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr failure;
    std::function<void(std::size_t)> task;
    WriteControl* control = nullptr;

    void finish() noexcept {
        { std::lock_guard lock(mutex); stopping = true; }
        ready.notify_all();
        for (auto& thread : workers) if (thread.joinable()) thread.join();
    }
    void workerLoop() {
        std::size_t observedEpoch = 0;
        for (;;) {
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [&] { return stopping || epoch != observedEpoch; });
                if (stopping) return;
                observedEpoch = epoch;
            }
            activeWriteControl = control;
            try {
                // Small chunks amortize the atomic claim without delaying Stop.
                while (!failed.load(std::memory_order_relaxed)) {
                    const auto first = next.fetch_add(16, std::memory_order_relaxed);
                    if (first >= taskCount) break;
                    const auto end = std::min(first + 16, taskCount);
                    for (auto i = first; i < end; ++i) { writeCheckpoint(); task(i); }
                }
            } catch (...) {
                failed = true;
                {
                    std::lock_guard lock(mutex);
                    if (!failure) failure = std::current_exception();
                }
                // Wake siblings that may already be paused at a checkpoint.
                if (control) control->stop();
            }
            activeWriteControl = nullptr;
            {
                std::lock_guard lock(mutex);
                if (--remaining == 0) done.notify_one();
            }
        }
    }
};
