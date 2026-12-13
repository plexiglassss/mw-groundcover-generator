// Differential terrain lookup regression against the pre-0.6.16 algorithms.
// The reference implementation intentionally retains reverse load-order scans,
// one-cell caches and all eight getAngleAt vertex reads.
#include "esp/ESFileContainer.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <thread>

namespace {
using Bytes = std::string;

template<class T> Bytes pod(T value) { return Bytes(reinterpret_cast<const char*>(&value), sizeof(value)); }
Bytes sub(const char* tag, const Bytes& data) { return Bytes(tag, 4) + pod(uint32_t(data.size())) + data; }
Bytes rec(const char* tag, const Bytes& data, uint32_t flags = 0) {
    return Bytes(tag, 4) + pod(uint32_t(data.size())) + pod(uint32_t(0)) + pod(flags) + data;
}
Bytes z(const std::string& value) { return value + '\0'; }
Bytes header() { return rec("TES3", sub("HEDR", pod(1.3f) + pod(uint32_t(0)) + Bytes(288, '\0') + pod(uint32_t(100)))); }
Bytes cell(int x, int y, const std::string& name, const std::optional<std::string>& region, uint32_t flags = 0) {
    return rec("CELL", sub("NAME", z(name)) + sub("DATA", pod(uint32_t(0)) + pod(int32_t(x)) + pod(int32_t(y)))
        + (region ? sub("RGNN", z(*region)) : ""), flags);
}
Bytes ltex(unsigned index, const std::string& label) {
    return rec("LTEX", sub("NAME", z(label)) + sub("INTV", pod(index)) + sub("DATA", z(label + ".dds")));
}
Bytes land(int x, int y, float height, unsigned texture, bool heights = true, bool textures = true, uint32_t flags = 0) {
    Bytes result = sub("INTV", pod(int32_t(x)) + pod(int32_t(y)));
    if (heights) {
        Bytes data = pod(height);
        for (int yy = 0; yy < 65; ++yy)
            for (int xx = 0; xx < 65; ++xx)
                data += pod(int8_t((xx * 7 + yy * 3 + x * 11 + y * 5) % 9 - 4));
        result += sub("VHGT", data + Bytes(3, '\0'));
    }
    if (textures) {
        Bytes data;
        for (int i = 0; i < 256; ++i) data += pod(uint16_t(texture));
        result += sub("VTEX", data);
    }
    return rec("LAND", result, flags);
}

struct Workspace {
    std::filesystem::path root;
    Workspace() {
        root = std::filesystem::temp_directory_path() / ("mwgc-terrain-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
    }
    ~Workspace() { std::error_code error; std::filesystem::remove_all(root, error); }
    std::filesystem::path write(const std::string& name, const Bytes& bytes) {
        auto path = root / name;
        std::ofstream out(path, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) throw std::runtime_error("fixture write failed");
        return path;
    }
};

struct LegacyTerrain {
    std::vector<ESFileRef> files;
    struct LandCache { int x, y; ESLandRef value; };
    struct FileCache { int x, y; ESFileRef value; };
    std::optional<LandCache> lands;
    std::optional<FileCache> owners;
    void load(const std::filesystem::path& path) {
        auto file = std::make_shared<ESFile>(); file->loadFile(path); files.push_back(file);
        lands.reset(); owners.reset();
    }
    ESLandRef getLand(int x, int y) {
        if (lands && lands->x == x && lands->y == y) return lands->value;
        ESLandRef result;
        for (auto i = files.rbegin(); i != files.rend(); ++i)
            if ((*i)->landExists(x, y)) { result = (*i)->getLand(x, y); break; }
        lands = LandCache{x, y, result}; return result;
    }
    ESFileRef getLandFile(int x, int y) {
        if (owners && owners->x == x && owners->y == y) return owners->value;
        ESFileRef result;
        for (auto i = files.rbegin(); i != files.rend(); ++i)
            if ((*i)->landExists(x, y)) { result = *i; break; }
        owners = FileCache{x, y, result}; return result;
    }
    ESFileContainer::CellInformation getCellInformation(int x, int y) {
        ESFileContainer::CellInformation result;
        for (auto i = files.rbegin(); i != files.rend(); ++i) {
            const auto c = (*i)->getCell(x, y); if (!c) continue;
            if (!result.name && c->getCellName()) result.name = c->getCellName();
            if (!result.region && c->getRegn()) result.region = c->getRegn();
            if (result.name && result.region) break;
        }
        return result;
    }
    std::set<GridId> getExteriorCellCoordinates() {
        std::set<GridId> result;
        for (auto& f : files) { auto c = f->getExteriorCellCoordinates(); result.insert(c.begin(), c.end()); }
        return result;
    }
    int getHeightAtVertex(int x, int y) {
        const int cx = int(floor(x / 64.0)), cy = int(floor(y / 64.0));
        auto l = getLand(cx, cy);
        if (!l || !l->getHeightData()) return DEFAULT_LAND_HEIGHT / 8;
        return l->getHeightData().value()[x - cx * 64][y - cy * 64];
    }
    float getHeightAt(float x, float y) {
        float vx = x / 8192 * 64, vy = y / 8192 * 64;
        int ix = int(floor(vx)), iy = int(floor(vy));
        float dx = vx - ix, dy = vy - iy;
        float t1 = getHeightAtVertex(ix, iy) * 8, t2 = getHeightAtVertex(ix + 1, iy) * 8;
        float b1 = getHeightAtVertex(ix, iy + 1) * 8, b2 = getHeightAtVertex(ix + 1, iy + 1) * 8;
        float midpoint = (b1 + t2) / 2.0;
        if (dx + dy <= 1) b2 = midpoint + (midpoint - t1); else t1 = midpoint + (midpoint - b2);
        float t = t1 * (1 - dx) + t2 * dx, b = b1 * (1 - dx) + b2 * dx;
        float h = t * (1 - dy) + b * dy;
        return h + 16;
    }
    Vector3 getAngleAt(float x, float y) {
        int ix = int(ceil(x / 8192 * 64)), iy = int(ceil(y / 8192 * 64));
        float vx[4] = {float(getHeightAtVertex(ix, iy)) * 8, float(getHeightAtVertex(ix, iy - 1)) * 8,
            float(getHeightAtVertex(ix - 1, iy)) * 8, float(getHeightAtVertex(ix - 1, iy - 1)) * 8};
        float vy[4] = {float(getHeightAtVertex(ix, iy)) * 8, float(getHeightAtVertex(ix - 1, iy)) * 8,
            float(getHeightAtVertex(ix, iy - 1)) * 8, float(getHeightAtVertex(ix - 1, iy - 1)) * 8};
        return {static_cast<float>(-(atan((vx[0] - vx[1]) / 128) + atan((vx[2] - vx[3]) / 128)) / 2),
            static_cast<float>((atan((vy[0] - vy[1]) / 128) + atan((vy[2] - vy[3]) / 128)) / 2), 0};
    }
    ESLTexRef getLandTexture(float x, float y) {
        int cx = int(floor(x / float(CELL_SIZE))), cy = int(floor(y / float(CELL_SIZE)));
        float ox = int(x) % int(CELL_SIZE), oy = int(y) % int(CELL_SIZE);
        int tx = int(floor(ox / float(LTEX_GRID_SIZE))), ty = int(floor(oy / float(LTEX_GRID_SIZE)));
        if (tx < 0) tx = 16 + tx; if (ty < 0) ty = 16 + ty;
        auto l = getLand(cx, cy); if (!l || !l->getLandTextures()) return nullptr;
        auto idx = l->getLandTextures().value()[tx][ty]; if (idx == 0) return nullptr;
        return getLandFile(cx, cy)->getLTex(idx - 1);
    }
};

void require(bool passed, const std::string& what) { if (!passed) throw std::runtime_error(what); }
bool same(float a, float b) { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); }
bool same(Vector3 a, Vector3 b) { return same(a.x, b.x) && same(a.y, b.y) && same(a.z, b.z); }
std::string textureResult(auto& terrain, float x, float y) {
    try { auto t = terrain.getLandTexture(x, y); return t ? "texture:" + t->getID() + ":" + t->getPath() : "none"; }
    catch (const std::exception& e) { return "error:" + std::string(e.what()); }
}

std::vector<std::pair<float, float>> samples() {
    std::vector<std::pair<float, float>> result;
    const std::vector<float> edge{-16384.25f, -16384, -16383.75f, -8192.25f, -8192, -8191.75f,
        -512.25f, -512, -511.75f, -128.25f, -128, -127.75f, -1, -0.25f, 0, 0.25f, 1,
        127.75f, 128, 128.25f, 511.75f, 512, 512.25f, 8191.75f, 8192, 8192.25f, 16384};
    for (float x : edge) for (float y : edge) result.emplace_back(x, y);
    std::mt19937 random(6318);
    std::uniform_real_distribution<float> coordinate(-24576, 24576);
    for (int i = 0; i < 10000; ++i) result.emplace_back(coordinate(random), coordinate(random));
    // Nearby dense candidates exercise cache hits within an unchanged square.
    for (int x = -70; x < 70; ++x) for (int y = -10; y < 10; ++y) result.emplace_back(x * 7.5f, y * 7.5f);
    return result;
}

void compare(ESFileContainer& actual, LegacyTerrain& old, const auto& points) {
    require(actual.getExteriorCellCoordinates() == old.getExteriorCellCoordinates(), "LAND coordinate union differs");
    for (int x = -3; x <= 3; ++x) for (int y = -3; y <= 3; ++y) {
        auto a = actual.getCellInformation(x, y), b = old.getCellInformation(x, y);
        require(a.name == b.name && a.region == b.region, "CELL name/region resolution differs");
        auto af = actual.getLandFile(x, y), bf = old.getLandFile(x, y);
        require(bool(af) == bool(bf) && (!af || af->getFilePath() == bf->getFilePath()), "LAND owning file differs");
        require(bool(actual.getLand(x, y)) == bool(old.getLand(x, y)), "LAND existence differs");
    }
    for (auto [x, y] : points) {
        require(same(actual.getHeightAt(x, y), old.getHeightAt(x, y)), "height float bits differ at " + std::to_string(x) + "," + std::to_string(y));
        require(same(actual.getAngleAt(x, y), old.getAngleAt(x, y)), "slope float bits differ at " + std::to_string(x) + "," + std::to_string(y));
        require(textureResult(actual, x, y) == textureResult(old, x, y), "texture or error differs");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        Workspace workspace;
        Bytes base = header() + ltex(0, "base_zero") + ltex(2, "base_two");
        for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y)
            base += cell(x, y, "Original " + std::to_string(x) + "," + std::to_string(y), "Original Region")
                + land(x, y, float(x * 16 + y * 32), x == 1 && y == -1 ? 2 : 1);
        const auto first = workspace.write("base.esm", base);
        const auto patch = workspace.write("override.esp", header() + ltex(0, "patch_zero")
            + land(0, 0, 600, 1, true, false) + land(-1, 0, 900, 1, false)
            + land(1, 1, 300, 1) + land(1, 1, 800, 1)
            + cell(0, 0, "", "Updated Region") + cell(1, 0, "Updated Name", std::nullopt)
            + cell(0, 1, "", "") + cell(1, 1, "Temporary Duplicate", "Temporary Region")
            + cell(1, 1, "", std::nullopt) + cell(-1, -1, "Flagged Cell", "Flagged Region", 0x20)
            + land(-2, 2, 125, 1, true, true, 0x20));
        const auto later = workspace.write("later.esp", header() + ltex(0, "later_zero")
            + land(0, 0, -500, 1) + land(-1, 0, -300, 1) + cell(1, 0, "", "Later Region"));
        const auto points = samples();
        ESFileContainer actual; LegacyTerrain old;
        compare(actual, old, points);
        actual.loadDataFile(first); old.load(first); compare(actual, old, points);
        actual.loadDataFile(patch); old.load(patch); compare(actual, old, points);
        require(actual.getCellInformation(0, 0).name == "Original 0,0", "empty NAME must retain earlier name");
        require(actual.getCellInformation(0, 0).region == "Updated Region", "latest RGNN must override");
        require(actual.getCellInformation(0, 1).region == "", "empty present RGNN must remain present");
        require(actual.getCellInformation(1, 1).name == "Original 1,1", "earlier duplicate CELL metadata must not survive last record");
        require(!actual.getLandTexture(100, 100), "LAND without VTEX must not merge earlier VTEX");
        require(actual.getHeightAtVertex(-1, 0) == DEFAULT_LAND_HEIGHT / 8, "LAND without VHGT must retain default height");
        // Populate a slope before a subsequent override and verify invalidation.
        auto copied = actual;
        actual.getAngleAt(8190, 100);
        actual.loadDataFile(later); old.load(later); compare(actual, old, points);
        require(!same(copied.getAngleAt(8190, 100), actual.getAngleAt(8190, 100)), "copied snapshot or reload slope invalidation failed");
        // Each reader gets its own bounded slope cache. All data lookups below
        // operate on one const snapshot concurrently with no loader running.
        std::vector<float> heights; std::vector<Vector3> angles; std::vector<std::string> textures;
        for (auto [x, y] : points) { heights.push_back(old.getHeightAt(x, y)); angles.push_back(old.getAngleAt(x, y)); textures.push_back(textureResult(old, x, y)); }
        std::atomic<bool> equal{true};
        std::vector<std::thread> threads;
        const auto& readonly = actual;
        for (int t = 0; t < 4; ++t) threads.emplace_back([&] {
            for (std::size_t i = 0; i < points.size(); ++i) {
                auto [x, y] = points[i];
                if (!same(readonly.getHeightAt(x, y), heights[i]) || !same(readonly.getAngleAt(x, y), angles[i])
                    || textureResult(readonly, x, y) != textures[i]) equal = false;
            }
        });
        for (auto& thread : threads) thread.join();
        require(equal, "parallel read results differ");
        // Reuse one exact object address after destruction, without retaining
        // the previous snapshot's thread-local cache values.
        alignas(ESFileContainer) std::byte memory[sizeof(ESFileContainer)];
        auto reused = new (memory) ESFileContainer(); reused->loadDataFile(first); reused->getAngleAt(8190, 100); reused->~ESFileContainer();
        reused = new (memory) ESFileContainer(); reused->loadDataFile(later);
        LegacyTerrain onlyLater; onlyLater.load(later);
        require(same(reused->getAngleAt(8190, 100), onlyLater.getAngleAt(8190, 100)), "reused object address returned stale slope");
        reused->~ESFileContainer();
        std::cout << "Terrain lookup regression passed: " << points.size() << " coordinates across four snapshots; bit-exact heights/slopes, texture errors, metadata, reload/copy/address reuse, and four parallel readers.\n";
        if (argc > 1 && std::string(argv[1]) == "--benchmark") {
            for (int i = 0; i < 100; ++i) { auto file = workspace.write("unused" + std::to_string(i) + ".esp", header()); actual.loadDataFile(file); old.load(file); }
            auto run = [&](auto& terrain) {
                double checksum = 0;
                auto start = std::chrono::steady_clock::now();
                for (int repeat = 0; repeat < 300000; ++repeat) {
                    float x = 8180 + (repeat % 4) * 10.0f, y = -16 + (repeat % 6) * 10.0f;
                    checksum += terrain.getHeightAt(x, y);
                    const auto angle = terrain.getAngleAt(x, y); checksum += angle.x + angle.y;
                }
                return std::pair(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), checksum);
            };
            auto before = run(old), after = run(actual);
            require(before.second == after.second, "benchmark checksum differs");
            std::cout << "Terrain border workload (300000 height+slope pairs, 103 plugins): legacy=" << before.first
                << "s indexed=" << after.first << "s ratio=" << before.first / after.first << "; checksum=" << after.second << '\n';
        }
        return 0;
    } catch (const std::exception& error) { std::cerr << "Terrain lookup regression failed: " << error.what() << '\n'; return 1; }
}
