#include "logic/WriteControl.h"
#include <thread>
#include <future>
#include <fstream>
#include <iostream>
#include <iterator>
using namespace std::chrono_literals;
using S = WriteControl::State;
namespace fs = std::filesystem;
int checks = 0;
void check(bool good, const char* message) {
    if (!good) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
    ++checks;
}
void awaitState(WriteControl& c, S s) {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (c.state() != s && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
    check(c.state() == s, "worker reached expected state");
}
std::string read(const fs::path& p) { std::ifstream in(p, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }
void write(const fs::path& p, const char* s) { std::ofstream out(p, std::ios::binary); out << s; out.close(); if (!out) throw std::runtime_error("test write failed"); }
int main() {
    {
        WriteControl c; c.togglePause(); check(c.state() == S::Pausing, "pause request pending");
        auto f = std::async(std::launch::async, [&] { WriteControlScope scope(c); writeCheckpoint(); return 42; });
        awaitState(c, S::Paused);
        check(f.wait_for(30ms) == std::future_status::timeout, "paused worker blocked");
        c.togglePause(); check(f.wait_for(5s) == std::future_status::ready && f.get() == 42, "resume continues same worker");
        check(c.state() == S::Running, "running state restored");
    }
    {
        WriteControl c; c.togglePause();
        auto f = std::async(std::launch::async, [&] { try { WriteControlScope scope(c); writeCheckpoint(); return false; } catch (const WriteCancelled&) { return true; } });
        awaitState(c, S::Paused); c.stop();
        check(f.wait_for(5s) == std::future_status::ready && f.get(), "stop wakes paused worker");
        c.togglePause(); check(c.state() == S::Stopping, "stop cannot be reversed");
    }
    {
        WriteControl c; c.stop(); bool cancelled = false;
        try { WriteControlScope scope(c); writeCheckpoint(); } catch (const WriteCancelled&) { cancelled = true; }
        check(cancelled, "stop while running");
        check(activeWriteControl == nullptr, "scope restored after cancellation");
    }
    const auto dir = fs::temp_directory_path() / ("mwgc-write-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir), "test directory reserved");
    struct Cleanup { fs::path dir; ~Cleanup() { std::error_code ec; fs::remove_all(dir, ec); } } cleanup{dir};
    const auto target = dir / "existing.esp";
    write(target, "ORIGINAL");
    {
        WriteControl c; bool cancelled = false;
        try { WriteControlScope scope(c); saveTransactionally(target, [&](const fs::path& p) { write(p, "PARTIAL"); c.stop(); writeCheckpoint(); }); }
        catch (const WriteCancelled&) { cancelled = true; }
        check(cancelled && read(target) == "ORIGINAL", "cancel during write preserves existing bytes");
        check(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 1, "temporary directory removed on stop");
    }
    {
        WriteControl c; bool cancelled = false;
        try { WriteControlScope scope(c); saveTransactionally(target, [&](const fs::path& p) { write(p, "COMPLETE"); c.stop(); }); }
        catch (const WriteCancelled&) { cancelled = true; }
        check(cancelled && read(target) == "ORIGINAL", "cancel after write but before commit preserves output");
    }
    {
        WriteControl c; auto missing = dir / "missing.esp"; bool cancelled = false;
        try { WriteControlScope scope(c); saveTransactionally(missing, [&](const fs::path& p) { write(p, "PARTIAL"); c.stop(); }); }
        catch (const WriteCancelled&) { cancelled = true; }
        check(cancelled && !fs::exists(missing), "stop does not create new output");
    }
    {
        bool failed = false;
        try { saveTransactionally(target, [&](const fs::path& p) { write(p, "PARTIAL"); throw std::runtime_error("simulated disk failure"); }); }
        catch (const std::runtime_error&) { failed = true; }
        check(failed && read(target) == "ORIGINAL", "writer failure preserves output");
        check(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 1, "failure cleans temporary directory");
    }
    {
        WriteControl c; auto f = std::async(std::launch::async, [&] {
            WriteControlScope scope(c); saveTransactionally(target, [&](const fs::path& p) { write(p, "COMPLETE"); c.togglePause(); });
        });
        awaitState(c, S::Paused);
        check(read(target) == "ORIGINAL", "pause before commit keeps existing output");
        c.togglePause(); check(f.wait_for(5s) == std::future_status::ready, "resume before commit completes"); f.get();
        check(read(target) == "COMPLETE", "successful write replaces old file");
        check(c.state() == S::Committing, "commit boundary reached");
        c.stop(); check(c.state() == S::Committing, "late stop cannot undo commit");
        check(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 1, "success cleans temporary directory");
    }
    {
        const auto missing = dir / "new.esp";
        saveTransactionally(missing, [&](const fs::path& p) { write(p, "NEW"); });
        check(read(missing) == "NEW", "uncontrolled CLI can write new output");
        const auto invalid = dir / "directory.esp"; fs::create_directory(invalid); write(invalid / "keep", "KEEP");
        bool failed = false;
        try { saveTransactionally(invalid, [&](const fs::path& p) { write(p, "FILE"); }); } catch (const fs::filesystem_error&) { failed = true; }
        check(failed && read(invalid / "keep") == "KEEP", "failed replacement leaves destination intact");
    }
    std::cout << checks << " write control and transactional output checks passed\n";
}
