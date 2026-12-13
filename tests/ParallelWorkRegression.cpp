// SPDX-License-Identifier: MIT
#include "logic/ParallelWork.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
std::atomic<std::size_t> checks{0};
std::atomic<long long> deadlineMs{0};
std::atomic<bool> finished{false};
long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void require(bool condition, const char* reason) {
    ++checks;
    if (!condition) throw std::runtime_error(reason);
}
template<class Predicate> void await(Predicate predicate, const char* reason) {
    const auto until=std::chrono::steady_clock::now()+5s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now()>=until) throw std::runtime_error(reason);
        std::this_thread::sleep_for(1ms);
    }
}
// A hard process watchdog also covers a faulty join/destructor: a regression
// fails CI rather than hanging inside std::future or a paused worker forever.
class Watchdog {
    std::thread thread;
public:
    Watchdog() : thread([] {
        while (!finished.load()) {
            const auto deadline=deadlineMs.load();
            if (deadline && nowMs()>deadline) {
                std::cerr << "Parallel work FAIL: scenario exceeded its 12-second hard deadline\n";
                std::_Exit(3);
            }
            std::this_thread::sleep_for(10ms);
        }
    }) {}
    ~Watchdog() { finished=true; thread.join(); }
};
template<class Function> void scenario(const std::string& name, Function function) {
    std::cout << "Parallel scenario: " << name << std::endl;
    deadlineMs=nowMs()+12000;
    function();
    deadlineMs=0;
}
class AsyncRun {
    WriteControl& control;
    std::atomic<bool>* release;
    std::promise<std::exception_ptr> promise;
    std::future<std::exception_ptr> future=promise.get_future();
    std::thread thread;
public:
    template<class Function> AsyncRun(WriteControl& value, Function function, std::atomic<bool>* releaseGate=nullptr)
        : control(value), release(releaseGate), thread([this,function=std::move(function)] {
            WriteControlScope scope(control);
            try { function(); promise.set_value(nullptr); }
            catch (...) { promise.set_value(std::current_exception()); }
        }) {}
    ~AsyncRun() {
        if (thread.joinable()) {
            control.stop();
            if (release) *release=true;
            thread.join();
        }
    }
    std::exception_ptr join() {
        if (future.wait_for(5s)!=std::future_status::ready) throw std::runtime_error("parallel run did not finish");
        auto result=future.get(); thread.join(); return result;
    }
};
bool isCancelled(std::exception_ptr result) {
    if (!result) return false;
    try { std::rethrow_exception(result); }
    catch (const WriteCancelled&) { return true; }
    catch (...) { return false; }
}
bool isExpectedFailure(std::exception_ptr result) {
    if (!result) return false;
    try { std::rethrow_exception(result); }
    catch (const std::runtime_error& e) { return std::string(e.what())=="intentional worker failure"; }
    catch (...) { return false; }
}
void indexedAndRepeated(unsigned workers) {
    ParallelWork pool(workers);
    require(pool.size()==workers,"worker size changed");
    for (unsigned repeat=0;repeat<4;++repeat) {
        for (const std::size_t count : {0u,1u,127u,128u,129u,4097u}) {
            std::vector<std::atomic<unsigned>> visits(count),values(count);
            for (std::size_t i=0;i<count;++i) { visits[i]=0;values[i]=0; }
            pool.run(count,[&](std::size_t i) {
                require(i<count,"out-of-range work index");
                visits[i].fetch_add(1);
                values[i]=static_cast<unsigned>((i*2654435761ULL+repeat)^0x61727);
                if ((i&127)==0) std::this_thread::yield();
            });
            for (std::size_t i=0;i<count;++i)
                require(visits[i]==1 && values[i]==static_cast<unsigned>((i*2654435761ULL+repeat)^0x61727),"missing/duplicate/incorrect work item");
        }
    }
    WriteControl control;
    {
        WriteControlScope scope(control);
        std::atomic<bool> wrong{false};
        pool.run(512,[&](std::size_t) { if (activeWriteControl!=&control) wrong=true; });
        require(!wrong,"worker did not receive current write controller");
    }
    std::atomic<bool> leaked{false};
    pool.run(512,[&](std::size_t) { if (activeWriteControl) leaked=true; });
    require(!leaked,"write controller leaked into later run");
    const auto coordinator=std::this_thread::get_id();
    std::atomic<unsigned> next{0};
    std::atomic<bool> incorrectSerial{false};
    pool.run(1024,[&](std::size_t i) {
        if (std::this_thread::get_id()!=coordinator || next.fetch_add(1)!=i) incorrectSerial=true;
    },false);
    require(!incorrectSerial && next==1024,"adaptive serial work did not stay in coordinator order");
}
void exceptionAndReuse(unsigned workers) {
    ParallelWork pool(workers);
    std::exception_ptr failure;
    try {
        pool.run(1024,[](std::size_t i) {
            if (i==263) throw std::runtime_error("intentional worker failure");
            if (!(i%16)) std::this_thread::yield();
        });
    } catch (...) { failure=std::current_exception(); }
    require(isExpectedFailure(failure),"worker exception was lost or changed");
    std::atomic<unsigned> completed{0};
    pool.run(1024,[&](std::size_t) { ++completed; });
    require(completed==1024,"pool unusable after exception");
}
void pauseResume(unsigned workers) {
    ParallelWork pool(workers);
    WriteControl control;
    std::atomic<unsigned> entered{0},completed{0};
    std::atomic<bool> release{false};
    AsyncRun run(control,[&] {
        pool.run(1024,[&](std::size_t) {
            ++entered;
            while (!release.load()) std::this_thread::sleep_for(1ms);
            ++completed;
        });
    },&release);
    // Hold exactly one pure operation per worker until Pause is requested.
    // After Resume there is no per-item sleep: coarse Windows timer ticks
    // must not turn 1024 tiny sleeps into a false join/watchdog failure.
    await([&] { return entered.load()==workers; },"pause run did not start");
    control.togglePause();
    release=true;
    await([&] {
        return control.state()==WriteControl::State::Paused && completed.load()>=workers;
    },"pause was not acknowledged");
    // Only the in-flight operations may finish before the next checkpoint.
    std::this_thread::sleep_for(20ms);
    require(completed==workers && entered==workers,"work continued while paused");
    control.togglePause();
    require(!run.join(),"resume produced an exception");
    require(completed==1024,"resume lost work");
    require(control.state()==WriteControl::State::Running,"resume left wrong controller state");
}
void stopRun(unsigned workers, bool paused) {
    ParallelWork pool(workers);
    WriteControl control;
    std::atomic<unsigned> completed{0};
    AsyncRun run(control,[&] {
        pool.run(50000,[&](std::size_t) { std::this_thread::sleep_for(50us); ++completed; });
    });
    await([&] { return completed.load()>=16; },"stop run did not start");
    if (paused) {
        control.togglePause();
        await([&] { return control.state()==WriteControl::State::Paused; },"stop/paused state not reached");
    }
    control.stop();
    require(isCancelled(run.join()),"stop did not propagate WriteCancelled");
    require(completed<50000,"stop let complete work run");
    // The pool must release the old controller and support another operation.
    WriteControl fresh;
    WriteControlScope scope(fresh);
    completed=0;
    pool.run(256,[&](std::size_t) { ++completed; });
    require(completed==256 && fresh.state()==WriteControl::State::Running,"pool retained stopped controller");
}
void alreadyStopped(unsigned workers) {
    ParallelWork pool(workers);
    WriteControl control; control.stop();
    WriteControlScope scope(control);
    std::atomic<unsigned> completed{0};
    bool cancelled=false;
    try { pool.run(1024,[&](std::size_t) { ++completed; }); }
    catch (const WriteCancelled&) { cancelled=true; }
    require(cancelled && completed==0,"already-stopped run executed callbacks");
}
void exceptionWhilePaused(unsigned workers) {
    ParallelWork pool(workers);
    WriteControl control;
    std::atomic<bool> entered{false},release{false};
    AsyncRun run(control,[&] {
        pool.run(8192,[&](std::size_t i) {
            if (i==0) {
                entered=true;
                while (!release.load()) std::this_thread::sleep_for(1ms);
                throw std::runtime_error("intentional worker failure");
            }
            std::this_thread::sleep_for(100us);
        });
    },&release);
    await([&] { return entered.load(); },"failing callback did not start");
    control.togglePause();
    await([&] { return control.state()==WriteControl::State::Paused; },"siblings did not pause");
    release=true;
    require(isExpectedFailure(run.join()),"paused siblings hid original exception or deadlocked");
    require(control.state()==WriteControl::State::Stopping,"failure did not wake paused siblings");
}
void lifetime(unsigned workers) {
    for (unsigned i=0;i<16;++i) { ParallelWork pool(workers); }
    if (workers==1) return;
    std::atomic<unsigned> living{0},entered{0};
    struct Sentinel {
        std::atomic<unsigned>& living;
        explicit Sentinel(std::atomic<unsigned>& counter) : living(counter) { ++living; }
        ~Sentinel() { --living; }
    };
    {
        ParallelWork pool(workers);
        pool.run(4096,[&](std::size_t) {
            thread_local std::unique_ptr<Sentinel> sentinel;
            if (!sentinel) { sentinel=std::make_unique<Sentinel>(living); ++entered; }
            std::this_thread::yield();
        });
        require(living>0 && living<=workers,"worker lifetime probes not installed");
    }
    require(entered>0 && living==0,"worker threads survived pool destructor");
}
}
int main() {
    Watchdog watchdog;
    try {
        for (unsigned workers : {1u,4u,8u}) {
            const auto suffix=" ("+std::to_string(workers)+" workers)";
            scenario("indices and repeated runs"+suffix,[&] { indexedAndRepeated(workers); });
            scenario("exception and reuse"+suffix,[&] { exceptionAndReuse(workers); });
            scenario("pause and resume"+suffix,[&] { pauseResume(workers); });
            scenario("stop while busy"+suffix,[&] { stopRun(workers,false); });
            scenario("stop while paused"+suffix,[&] { stopRun(workers,true); });
            scenario("already stopped"+suffix,[&] { alreadyStopped(workers); });
            scenario("constructor/destructor lifetime"+suffix,[&] { lifetime(workers); });
            if (workers>1) scenario("exception with paused siblings"+suffix,[&] { exceptionWhilePaused(workers); });
        }
        std::cout << "Parallel work PASS: " << checks.load() << " checks across 1/4/8 workers; 23 deadline-bounded scenarios.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "Parallel work FAIL: " << error.what() << '\n';
        return EXIT_FAILURE;
    } catch (...) {
        std::cerr << "Parallel work FAIL: unexpected non-standard exception\n";
        return EXIT_FAILURE;
    }
}
