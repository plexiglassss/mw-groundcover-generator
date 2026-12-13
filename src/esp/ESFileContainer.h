#ifndef _ESBASE_H_
#define _ESBASE_H_

#include <map>
#include <vector>
#include <memory>
#include <set>
#include <string>
#include <cassert>
#include <cstdint>
#include <unordered_map>

#include "math/Vector3.h"
#include "ESFile.h"


const unsigned CELL_SIZE = 8192;
const unsigned LTEX_GRID_SIZE = 512;
const int DEFAULT_LAND_HEIGHT = -2048;

class ESFileContainer {
public:
    struct CellInformation {
        std::optional<std::string> name;
        std::optional<std::string> region;
    };

private:

    /**
    * Contains a list of the files. This is needed as some records canot be overwriten. (Cells for example),
    * so need to be stored on a per file basis.
    */
    std::vector<ESFileRef> mFile;
    ContainerMetadataIndex mContainerMetadata;
    StaticModelMetadataIndex mStaticModels;
    StaticModelMetadataIndex mDoorModels;

public:
    struct ReferenceResolutionStats {
        std::size_t entries = 0, overrides = 0, deleted = 0, moved = 0, active = 0, invalidMasterSlots = 0;
    };
private:
    // Non-owning references into mFile. Rebuilt after loading additional plugins.
    std::optional<std::map<GridId, std::vector<const ESCellReference*>>> resolvedExteriorRefs;
    ReferenceResolutionStats referenceStats;
    void resolveExteriorReferences();

    // Built in load order, once per loaded plugin. Querying terrain is then
    // read-only: neighbour sampling never scans the complete plugin list or
    // mutates shared last-cell caches. Loading and querying remain separate
    // phases; callers must not load plugins concurrently with readers.
    struct LandRecord {
        ESLandRef land;
        ESFileRef file;
    };
    struct CoordinateHash {
        std::size_t operator()(uint64_t value) const noexcept {
            // Mix both signed coordinates, including when a hash table uses
            // power-of-two bucket counts (one coordinate occupies high bits).
            value ^= value >> 30;
            value *= UINT64_C(0xbf58476d1ce4e5b9);
            value ^= value >> 27;
            value *= UINT64_C(0x94d049bb133111eb);
            value ^= value >> 31;
            return static_cast<std::size_t>(value);
        }
    };
    static uint64_t coordinateKey(int x, int y) noexcept {
        return (uint64_t(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y);
    }
    static uint64_t nextTerrainRevision();
    uint64_t terrainRevision = nextTerrainRevision();
    std::unordered_map<uint64_t, LandRecord, CoordinateHash> landIndex;
    std::unordered_map<uint64_t, CellInformation, CoordinateHash> cellInformationIndex;
    std::set<GridId> exteriorCoordinates;

public:
    ESLandRef getLand(int squX, int squY) const;
    ESFileRef getLandFile(int squX, int squY) const;

    ESFileRef loadDataFile(const std::filesystem::path &file, bool collectContainerMetadata = false, bool collectStaticModels = false,
        bool collectDoorModels = false);
    const std::string* getDoorModelPath(const std::string& id) const { return mDoorModels.find(id); }

    const std::string* getStaticModelPath(const std::string& id) const { return mStaticModels.find(id); }
    std::set<GridId> getExteriorReferenceCellCoordinates();
    const ReferenceResolutionStats& getReferenceResolutionStats() { resolveExteriorReferences(); return referenceStats; }

    const ContainerMetadata* getContainerMetadata(const std::string& id) const { return mContainerMetadata.find(id); }
    bool hasUnidentifiedContainerMetadata() const { return mContainerMetadata.hasUnidentifiedRecord(); }
    std::size_t getUnidentifiedContainerMetadataCount() const { return mContainerMetadata.getUnidentifiedRecordCount(); }
    std::size_t getAmbiguousContainerMetadataCount() const { return mContainerMetadata.getAmbiguousRecordCount(); }

    CellInformation getCellInformation(int x, int y) const;

    std::vector<ESCellReference> getExteriorCellReferences(int x, int y);
    // Preserves the resolver's order without copying each reference/name.
    // The view is valid until another load, a rebuild, or container destruction.
    // Resolve during serial preparation; loading/first resolution is not concurrent.
    const std::vector<const ESCellReference*>& getExteriorCellReferenceView(int x, int y);

    ESLTexRef getLandTexture(float posX, float posY) const;

    std::set<GridId> getExteriorCellCoordinates() const;

    int getHeightAtVertex(int vertexX, int vertexY) const;

    float getHeightAt(float positionX, float positionY) const;

    Vector3 getAngleAt(float x, float y) const;
};

#endif
