#include "logic/WriteControl.h"
#include "ESFileContainer.h"

#include <optional>
#include <stdexcept>
#include <tuple>
#include <array>
#include <atomic>

uint64_t ESFileContainer::nextTerrainRevision() {
    // A new container at a reused address and a later plugin load must never
    // reuse a thread's previous slope values. Copies can share a revision
    // because they contain the identical terrain snapshot until the next load.
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

ESFileRef ESFileContainer::loadDataFile(const std::filesystem::path &file, bool collectContainerMetadata, bool collectStaticModels,
    bool collectDoorModels) {
    auto esFile = ESFileRef(new ESFile());
    esFile->loadFile(file, collectContainerMetadata, collectStaticModels, collectDoorModels);
    if (collectContainerMetadata) {
        for (const auto& metadata: esFile->getContainerMetadata()) mContainerMetadata.apply(metadata);
        for (const auto& identity: esFile->getOtherObjectIdentities()) mContainerMetadata.markOtherObject(identity);
    }
    if (collectStaticModels) {
        for (const auto& metadata : esFile->getStaticModels()) mStaticModels.apply(metadata);
        for (const auto& identity : esFile->getNonStaticIdentities()) mStaticModels.markNonStatic(identity);
    }
    if (collectDoorModels) {
        for (const auto& metadata : esFile->getDoorModels()) mDoorModels.apply(metadata);
        for (const auto& identity : esFile->getNonDoorIdentities()) mDoorModels.markNonStatic(identity);
    }
    mFile.push_back(esFile);
    resolvedExteriorRefs.reset();
    terrainRevision = nextTerrainRevision();
    for (const auto& grid : esFile->getExteriorCellCoordinates()) {
        writeCheckpoint();
        landIndex.insert_or_assign(coordinateKey(grid.x, grid.y), LandRecord{esFile->getLand(grid.x, grid.y), esFile});
        exteriorCoordinates.insert(grid);
    }
    for (const auto& [grid, cell] : esFile->getExteriorCells()) {
        writeCheckpoint();
        auto& info = cellInformationIndex[coordinateKey(grid.x, grid.y)];
        // Empty NAMEs become nullopt in the existing reader; empty RGNN is a
        // present value. Preserve those independent fallback rules exactly.
        if (cell->getCellName().has_value()) info.name = cell->getCellName();
        if (cell->getRegn().has_value()) info.region = cell->getRegn();
    }
    return esFile;
}

void ESFileContainer::resolveExteriorReferences() {
    if (resolvedExteriorRefs) return;
    referenceStats = {};
    resolvedExteriorRefs.emplace();
    // A TES3 content FRMR is a 24-bit local number plus a 1-based MAST slot.
    // Slot zero means the current plugin, NOT the global load-order index.
    // Intern plugin names so two plugins with identical local numbers do not collide.
    std::map<std::string, std::size_t> pluginIds;
    auto intern = [&](const std::string& name) {
        return pluginIds.try_emplace(normalizeContainerId(name), pluginIds.size()).first->second;
    };
    struct FileIdentity { std::size_t self; std::vector<std::size_t> masters; };
    std::vector<FileIdentity> identities;
    std::map<GridId, std::vector<std::pair<std::size_t, const std::vector<ESCellReference>*>>> bySourceCell;
    for (std::size_t i = 0; i < mFile.size(); ++i) {
        writeCheckpoint();
        const auto& file = mFile[i];
        const auto utf8 = file->getFilePath().filename().u8string();
        FileIdentity identity{intern(std::string(utf8.begin(), utf8.end())), {}};
        for (const auto& master : file->getMasters()) identity.masters.push_back(intern(master));
        identities.push_back(std::move(identity));
        for (const auto& [grid, cell] : file->getExteriorCells())
            if (!cell->getReferences().empty()) bySourceCell[grid].emplace_back(i, &cell->getReferences());
    }
    // The engine processes normal content references in their original CELL.
    // A moved reference keeps that identity but is leased to its CNDT target.
    // Resolve one original cell at a time, keeping memory proportional to the
    // active references rather than a global tree of copied reference records.
    for (const auto& [source, blocks] : bySourceCell) {
        writeCheckpoint();
        using Key = std::tuple<std::size_t, uint32_t, uint32_t>;
        std::map<Key, const ESCellReference*> winners;
        for (const auto& [i, refs] : blocks) {
            const auto& identity = identities[i];
            for (const auto& ref : *refs) {
                writeCheckpoint();
                ++referenceStats.entries;
                const auto slot = ref.reference >> 24;
                const auto local = ref.reference & 0x00ffffffu;
                std::size_t owner = identity.self;
                uint32_t unresolvedSlot = 0;
                if (slot != 0) {
                    if (slot <= identity.masters.size()) owner = identity.masters[slot - 1];
                    else {
                        // Bad MAST index: do not let a malformed override erase
                        // another plugin's valid object or a local reference.
                        unresolvedSlot = slot;
                        ++referenceStats.invalidMasterSlots;
                    }
                }
                const Key key(owner, local, unresolvedSlot);
                if (!winners.try_emplace(key, &ref).second) {
                    winners[key] = &ref;
                    ++referenceStats.overrides;
                }
            }
        }
        for (const auto& [key, ref] : winners) {
            writeCheckpoint();
            if (ref->deleted) { ++referenceStats.deleted; continue; }
            GridId target = source;
            if (ref->movedTarget) {
                target = GridId((*ref->movedTarget)[0], (*ref->movedTarget)[1]);
                ++referenceStats.moved;
            }
            (*resolvedExteriorRefs)[target].push_back(ref);
            ++referenceStats.active;
        }
    }
}

std::set<GridId> ESFileContainer::getExteriorReferenceCellCoordinates() {
    resolveExteriorReferences();
    std::set<GridId> result;
    for (const auto& [grid, refs] : *resolvedExteriorRefs) result.insert(grid);
    return result;
}

ESFileContainer::CellInformation ESFileContainer::getCellInformation(int x, int y) const {
    const auto found = cellInformationIndex.find(coordinateKey(x, y));
    return found == cellInformationIndex.end() ? CellInformation{} : found->second;
}

std::vector<ESCellReference> ESFileContainer::getExteriorCellReferences(int x, int y) {
    std::vector<ESCellReference> result;
    const auto& references = getExteriorCellReferenceView(x, y);
    result.reserve(references.size());
    for (const auto* ref : references) result.push_back(*ref);
    return result;
}

const std::vector<const ESCellReference*>& ESFileContainer::getExteriorCellReferenceView(int x, int y) {
    resolveExteriorReferences();
    static const std::vector<const ESCellReference*> empty;
    const auto found = resolvedExteriorRefs->find(GridId(x, y));
    return found == resolvedExteriorRefs->end() ? empty : found->second;
}

ESLandRef ESFileContainer::getLand(int squX, int squY) const {
    const auto found = landIndex.find(coordinateKey(squX, squY));
    return found == landIndex.end() ? nullptr : found->second.land;
}

ESFileRef ESFileContainer::getLandFile(int squX, int squY) const {
    const auto found = landIndex.find(coordinateKey(squX, squY));
    return found == landIndex.end() ? nullptr : found->second.file;
}

std::set<GridId> ESFileContainer::getExteriorCellCoordinates() const {
    return exteriorCoordinates;
}

ESLTexRef ESFileContainer::getLandTexture(float posX, float posY) const {
    int cellX = (int) floor(posX / (float) CELL_SIZE);
    int cellY = (int) floor(posY / (float) CELL_SIZE);

    float offx = (int) (posX) % (int) CELL_SIZE;
    int squx = floor(offx / (float) LTEX_GRID_SIZE);
    if (squx < 0) {
        squx = 16 + squx;
    }

    float offy = (int) (posY) % (int) CELL_SIZE;
    int squy = floor(offy / (float) LTEX_GRID_SIZE);
    if (squy < 0) {
        squy = 16 + squy;
    }

    const auto land = getLand(cellX, cellY);
    if (land == nullptr) {
        return nullptr;
    }

    const auto& ltex = land->getLandTextures();
    if (!ltex.has_value()) {
        return nullptr;
    }
    const auto ltexIdx = ltex.value()[squx][squy];
    if (ltexIdx == 0) {
        return nullptr;
    }

    const auto file = getLandFile(cellX, cellY);
    if (file == nullptr) {
        throw std::runtime_error("Internal error: found LAND texture data but could not resolve the owning plugin for cell " + std::to_string(cellX) + ", " + std::to_string(cellY));
    }
    return file->getLTex(ltexIdx - 1);
}


int ESFileContainer::getHeightAtVertex(int vertexX, int vertexY) const {
    int cellX = floor(vertexX / 64.0);
    int cellY = floor(vertexY / 64.0);
    auto land = getLand(cellX, cellY);
    if (land == nullptr) {
        return DEFAULT_LAND_HEIGHT / 8;
    }
    if (!land->getHeightData().has_value()) {
        return DEFAULT_LAND_HEIGHT / 8;
    }

    int vertexOffsetX = vertexX - cellX * 64;
    int vertexOffsetY = vertexY - cellY * 64;
    return land->getHeightData().value()[vertexOffsetX][vertexOffsetY];
}

float ESFileContainer::getHeightAt(float positionX, float positionY) const {
    float vertexPositionX = positionX / 8192 * 64;
    float vertexPositionY = positionY / 8192 * 64;

    int vertexIndexX = floor(vertexPositionX);
    int vertexIndexY = floor(vertexPositionY);

    float diffX = vertexPositionX - vertexIndexX;
    float diffY = vertexPositionY - vertexIndexY;

    float t1 = getHeightAtVertex(vertexIndexX, vertexIndexY) * 8;
    float t2 = getHeightAtVertex(vertexIndexX + 1, vertexIndexY) * 8;
    float b1 = getHeightAtVertex(vertexIndexX, vertexIndexY + 1) * 8;
    float b2 = getHeightAtVertex(vertexIndexX + 1, vertexIndexY + 1) * 8;

    float midpoint = (b1 + t2) / 2.0;

    if (diffX + diffY <= 1) {
        b2 = midpoint + (midpoint - t1);
    } else {
        t1 = midpoint + (midpoint - b2);
    }

    float t = (t1 * (1 - diffX)) + (t2 * (diffX));
    float b = (b1 * (1 - diffX)) + (b2 * (diffX));

    float h = (t * (1 - diffY)) + (b * (diffY));

    return h + 16;
}


Vector3 ESFileContainer::getAngleAt(float x, float y) const {
    int vertexIndexX = ceil(x / 8192 * (64));
    int vertexIndexY = ceil(y / 8192 * (64));

    // Grass candidates reuse the same 128-unit terrain square. Keep a small
    // direct-mapped cache per thread, with no lifetime-owning references and
    // fixed memory per worker independent of the loaded world's size.
    struct AngleEntry {
        uint64_t revision = 0;
        uint64_t key = 0;
        Vector3 angle{};
    };
    thread_local std::array<AngleEntry, 256> angles;
    const uint64_t key = coordinateKey(vertexIndexX, vertexIndexY);
    auto& cached = angles[CoordinateHash{}(key) % angles.size()];
    if (cached.revision == terrainRevision && cached.key == key) return cached.angle;

    float vx[4] = {
            (float) getHeightAtVertex(vertexIndexX, vertexIndexY) * 8,
            (float) getHeightAtVertex(vertexIndexX, vertexIndexY - 1) * 8,
            (float) getHeightAtVertex(vertexIndexX - 1, vertexIndexY) * 8,
            (float) getHeightAtVertex(vertexIndexX - 1, vertexIndexY - 1) * 8,
    };

    // The previous vy array queried the same four vertices again. Reuse the
    // identical float values without changing the subtraction/atan order.
    const Vector3 result {
            .x = static_cast<float>(-(atan((vx[0] - vx[1]) / 128) + atan((vx[2] - vx[3]) / 128)) / 2),
            .y = static_cast<float>((atan((vx[0] - vx[2]) / 128) + atan((vx[1] - vx[3]) / 128)) / 2),
            .z = 0,
    };
    cached = AngleEntry{terrainRevision, key, result};
    return result;
}
