#include "logic/Generator.h"
#include <iostream>
#include <vector>
#include <cstdlib>
#include <charconv>
#include <cstring>
#include "spdlog/sinks/basic_file_sink.h"
#include <thread>
#include "logic/WriteControl.h"
int main(int argc, char** argv) {
    if (argc < 5) {
        std::cerr << "Usage: MWGroundcoverArchitectureSmoke <ini> <input ESP> <output ESP> <openmw.cfg> [additional input plugins in load order...]\n";
        return 2;
    }
    bool ok = false;
    unsigned seed = 42;
    if (const char* value = std::getenv("MWGC_TEST_SEED")) {
        const auto end = value + std::strlen(value);
        const auto parsed = std::from_chars(value, end, seed);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            std::cerr << "Invalid MWGC_TEST_SEED\n";
            return 2;
        }
    }
    std::vector<spdlog::sink_ptr> sinks;
    if (const char* path = std::getenv("MWGC_TEST_LOG"); path && *path)
        sinks.push_back(std::make_shared<spdlog::sinks::basic_file_sink_mt>(path, true));
    auto logger = std::make_shared<spdlog::logger>("architecture-smoke", sinks.begin(), sinks.end());
    std::vector<std::filesystem::path> inputs{argv[2]};
    for (int i = 5; i < argc; ++i) inputs.emplace_back(argv[i]);
    const char* env = std::getenv("MWGC_TEST_WRITE_CONTROL");
    const std::string mode = env ? env : "";
    WriteControl control;
    WriteControlScope scope(control);
    std::thread controller;
    bool requested = false, observedPause = false, cancelled = false, failed = false;
    Generator gen(logger, [&](int, std::string message) {
        if (requested) return;
        if ((mode == "stopLoad" && message.starts_with("Loading:")) ||
            (mode == "stopCell" && message.starts_with("Processing cell:")) ||
            (mode == "stopSave" && message.starts_with("Saving plugin file to:"))) {
            requested = true;
            control.stop();
        } else if ((mode == "pauseCell" || mode == "stopPaused") && message.starts_with("Processing cell:")) {
            requested = true;
            control.togglePause();
            controller = std::thread([&] {
                using namespace std::chrono_literals;
                auto deadline = std::chrono::steady_clock::now() + 5s;
                while (control.state() != WriteControl::State::Paused && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(1ms);
                observedPause = control.state() == WriteControl::State::Paused;
                if (observedPause && mode == "pauseCell") control.togglePause();
                else control.stop();
            });
        }
    },
        [&](const std::string& msg){ok=true;std::cout<<msg<<'\n';},
        [&](const std::exception& e){failed=true;std::cerr<<e.what()<<'\n';},
        argv[1], inputs, argv[3], seed, argv[4]);
    try {
        if (const char* existing = std::getenv("MWGC_TEST_REGENERATE"); existing && *existing)
            gen.generateFromExisting(existing, RegenerateOptions{});
        else gen.generate();
    } catch (const WriteCancelled&) { cancelled = true; }
    if (controller.joinable()) controller.join();
    if (mode.starts_with("stop")) return requested && cancelled && !ok && !failed &&
        (mode != "stopPaused" || observedPause) ? 0 : 1;
    if (mode == "pauseCell") return requested && observedPause && ok && !failed && !cancelled ? 0 : 1;
    return ok && !failed && !cancelled ? 0 : 1;
}
