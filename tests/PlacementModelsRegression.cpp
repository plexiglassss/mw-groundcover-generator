#include "logic/PlacementModels.h"
#include "esp/ESFileContainer.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using Bytes = std::string;
unsigned checks = 0;
void require(bool value, const char* description) {
    ++checks;
    if (!value) throw std::runtime_error(description);
}
template<class T> Bytes pod(T value) { return {reinterpret_cast<const char*>(&value), sizeof(value)}; }
Bytes sub(const char* type, const Bytes& value) { return Bytes(type, 4) + pod(uint32_t(value.size())) + value; }
Bytes rec(const char* type, const Bytes& value, uint32_t flags = 0) {
    return Bytes(type, 4) + pod(uint32_t(value.size())) + pod(uint32_t(0)) + pod(flags) + value;
}
Bytes z(const std::string& s) { return s + '\0'; }
Bytes header(const std::string& master = {}) {
    return rec("TES3", sub("HEDR", Bytes(300, '\0')) + (master.empty() ? "" : sub("MAST", z(master))));
}
Bytes model(const std::string& id, const std::string& path, uint32_t flags = 0) {
    return rec("STAT", sub("NAME", z(id)) + sub("MODL", z(path)), flags);
}
Bytes reference(uint32_t number, const std::string& id, bool deleted = false) {
    return sub("FRMR", pod(number)) + sub("NAME", z(id))
        + sub("DATA", pod(0.0f) + pod(0.0f) + pod(16.0f) + pod(0.0f) + pod(0.0f) + pod(0.0f))
        + (deleted ? sub("DELE", pod(uint32_t(0))) : "");
}
Bytes cell(int x, int y, const Bytes& references) {
    return rec("CELL", sub("NAME", z("")) + sub("DATA", pod(uint32_t(0)) + pod(int32_t(x)) + pod(int32_t(y))) + references);
}
struct Workspace {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("mwgc-placement-models-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() { std::filesystem::create_directories(root); }
    ~Workspace() { std::error_code ec; std::filesystem::remove_all(root, ec); }
    std::filesystem::path write(const char* name, const Bytes& data) {
        const auto path = root / name;
        std::ofstream stream(path, std::ios::binary);
        stream.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!stream) throw std::runtime_error("fixture write failed");
        return path;
    }
};
std::string lookup(const StaticModelMetadataIndex& index, const std::string& id) {
    const auto* value = index.find(id);
    return value ? *value : "<absent>";
}
void oldLoad(const std::filesystem::path& path, StaticModelMetadataIndex& index) {
    ESFile file;
    file.loadFile(path, false, true, false);
    for (const auto& metadata : file.getStaticModels()) index.apply(metadata);
    for (const auto& identity : file.getNonStaticIdentities()) index.markNonStatic(identity);
}
}

int main() {
    try {
        Workspace workspace;
        const auto a = workspace.write("base.esm", header() + model("same", "base.nif")
            + model("deleted", "old.nif") + model("header_deleted", "old.nif")
            + model("invalid", "old.nif") + model("masked", "old.nif") + model("door_masked", "old.nif")
            + model("ambiguous_a", "old.nif") + model("ambiguous_b", "old.nif")
            + model("script_name", "untouched.nif")
            + cell(-1, 0, reference(1, "original") + reference(2, "remove_me") + reference(3, "stable")));
        const auto b = workspace.write("excluded.esp", header("base.esm") + model("same", "excluded.nif")
            + rec("STAT", sub("NAME", z("deleted")) + sub("DELE", pod(uint32_t(0))))
            + model("header_deleted", "deleted.nif", 0x20u)
            + rec("STAT", sub("NAME", z("invalid")) + sub("MODL", z("one.nif")) + sub("MODL", z("two.nif")))
            + rec("CONT", sub("NAME", z("masked"))) + rec("DOOR", sub("NAME", z("door_masked")))
            + rec("STAT", sub("NAME", z("ambiguous_a")) + sub("NAME", z("ambiguous_b")) + sub("MODL", z("unsafe.nif")))
            + rec("SCPT", sub("NAME", z("script_name")))
            + cell(-1, 0, reference(0x01000001u, "excluded_reference")));
        const auto c = workspace.write("last.esp", header("base.esm") + model("same", "last.nif")
            + model("masked", "still_unsafe.nif") + model("last_only", "last_only.nif")
            + cell(-1, 0, sub("MVRF", pod(0x01000001u)) + sub("CNDT", pod(int32_t(2)) + pod(int32_t(-3)))
                + reference(0x01000001u, "moved") + reference(0x01000002u, "remove_me", true)
                + reference(0xff000001u, "isolated_bad_slot") + reference(4, "local")));

        ESFileContainer world;
        StaticModelMetadataIndex actual, old;
        const auto parsedA = world.loadDataFile(a, false, true, false);
        require(parsedA && parsedA->getFilePath() == a, "load returns the retained parsed world file");
        applyPlacementModels(*parsedA, actual);
        oldLoad(a, old);
        loadPlacementModels(b, actual);
        oldLoad(b, old);
        require(lookup(actual, "same") == "excluded.nif", "excluded metadata participates in placement order");
        require(*world.getStaticModelPath("same") == "base.nif", "excluded metadata cannot override world collision model");
        require(world.getExteriorCellReferenceView(-1, 0).front()->name == "original", "excluded CELL references stay outside world");
        const auto parsedC = world.loadDataFile(c, false, true, false);
        applyPlacementModels(*parsedC, actual);
        oldLoad(c, old);
        for (const auto* id : {"same", "SAME", "deleted", "header_deleted", "invalid", "masked", "door_masked", "ambiguous_a", "ambiguous_b", "script_name", "last_only", "absent"})
            require(lookup(actual, id) == lookup(old, id), "metadata-only and existing full-reader index results agree");
        require(lookup(actual, "same") == "last.nif", "later world metadata wins in original input order");
        for (const auto* id : {"deleted", "header_deleted", "invalid", "masked", "door_masked", "ambiguous_a", "ambiguous_b"})
            require(actual.find(id) == nullptr, "negative winners and cross-type masks are retained");
        require(lookup(actual, "script_name") == "untouched.nif", "non-placeable names do not mask STATs");

        const auto& source = world.getExteriorCellReferenceView(-1, 0);
        require(source.size() == 3, "source contains stable, local and isolated bad-master references");
        require(source[0]->name == "stable" && source[1]->name == "isolated_bad_slot" && source[2]->name == "local", "view retains canonical resolver order");
        const auto& target = world.getExteriorCellReferenceView(2, -3);
        require(target.size() == 1 && target[0]->name == "moved", "moved reference is leased to its target");
        require(&world.getExteriorCellReferenceView(-1, 0) == &source, "repeat lookup returns the same stable vector");
        require(&world.getExteriorCellReferenceView(50, 50) == &world.getExteriorCellReferenceView(51, 51), "missing cells share a stable empty view");
        const auto copies = world.getExteriorCellReferences(-1, 0);
        require(copies.size() == source.size(), "copy API keeps its behavior");
        for (std::size_t i = 0; i < copies.size(); ++i) {
            require(copies[i].reference == source[i]->reference && copies[i].name == source[i]->name, "copy and view sequence agree");
            require(&copies[i] != source[i], "copy getter still owns independent values");
        }
        const auto stats = world.getReferenceResolutionStats();
        require(stats.entries == 7 && stats.overrides == 2 && stats.deleted == 1 && stats.moved == 1 && stats.active == 4 && stats.invalidMasterSlots == 1, "resolution statistics unchanged");
        StaticModelMetadataIndex reused;
        std::filesystem::remove(c);
        applyPlacementModels(*parsedC, reused);
        require(lookup(reused, "last_only") == "last_only.nif", "world metadata reused without reopening removed source");

        const auto skipped = workspace.write("skip.esp", header() + rec("CELL", Bytes(8 * 1024 * 1024, '\xff'))
            + rec("LAND", "invalid") + rec("LTEX", "invalid") + model("after_skipped", "after.nif"));
        loadPlacementModels(skipped, actual);
        require(lookup(actual, "after_skipped") == "after.nif", "whole unrelated payloads skipped, following STAT still read");
        bool fullRejected = false;
        try { ESFile full; full.loadFile(skipped, false, true, false); } catch (const std::runtime_error&) { fullRejected = true; }
        require(fullRejected, "full reader rejects the intentionally invalid CELL fixture");
        const auto truncated = workspace.write("truncated.esp", header() + Bytes("CELL", 4) + pod(uint32_t(100)) + pod(uint32_t(0)) + pod(uint32_t(0)) + "short");
        bool outerRejected = false;
        try { loadPlacementModels(truncated, actual); } catch (const std::runtime_error&) { outerRejected = true; }
        require(outerRejected, "metadata-only traversal still enforces outer record/file boundaries");
        WriteControl control;
        control.stop();
        bool cancelled = false;
        try { WriteControlScope scope(control); loadPlacementModels(b, actual); } catch (const WriteCancelled&) { cancelled = true; }
        require(cancelled, "metadata-only reads retain stop checkpoints");
        std::cout << "Placement model and reference-view regression: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Placement model regression failed after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
