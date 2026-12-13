#ifndef _ESDATA_H_
#define _ESDATA_H_

#include <map>
#include <list>
#include <set>
#include <cstring>
#include <vector>
#include <filesystem>
#include <ostream>

#include "spdlog/fmt/fmt.h"

#include "ESCell.h"
#include "ESLand.h"
#include "ESLTex.h"
#include "ContainerMetadata.h"
#include "StaticModelMetadata.h"

class GridId {
public:
    int x;
    int y;

    GridId(const int x, const int y);

    static GridId fromPosition(const double x, const double y);

    bool operator==(const GridId &rhs) const;
    bool operator!=(const GridId &rhs) const;
    bool operator<(const GridId &rhs) const;

    friend std::ostream& operator<<(std::ostream& os, const GridId& id);
};

template<>
struct fmt::formatter<GridId> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const GridId& input, FormatContext& ctx) const {
        return fmt::format_to(ctx.out(), "({}, {})", input.x, input.y);
    }
};

class ESFile;
typedef std::shared_ptr<ESFile> ESFileRef;

/**
* Holds the data for a single Morrowind file.
*/
class ESFile {
private:
    std::filesystem::path filePath;
    std::vector<std::string> masters;
    /**
    * A list of exterior cells, listed by grid
    */
    std::map<GridId, ESCellRef> mpExteriorCell;

    std::map<GridId, ESLandRef> mpLand;

    std::map<long, ESLTexRef> mLandTex;
    std::vector<ESLTexRef> mLandTexVec;
    std::vector<ContainerMetadata> mContainerMetadata;
    std::vector<BaseObjectIdentity> mOtherObjectIdentities;
    std::vector<StaticModelMetadata> mStaticModels;
    std::vector<BaseObjectIdentity> mNonStaticIdentities;
    std::vector<StaticModelMetadata> mDoorModels;
    std::vector<BaseObjectIdentity> mNonDoorIdentities;
public:

    const std::filesystem::path& getFilePath() {
        return filePath;
    }

    void loadFile(const std::filesystem::path &pFile, bool collectContainerMetadata = false, bool collectStaticModels = false,
        bool collectDoorModels = false);
    const std::vector<std::string>& getMasters() const { return masters; }
    const std::map<GridId, ESCellRef>& getExteriorCells() const { return mpExteriorCell; }
    const std::vector<StaticModelMetadata>& getDoorModels() const { return mDoorModels; }
    const std::vector<BaseObjectIdentity>& getNonDoorIdentities() const { return mNonDoorIdentities; }

    const std::vector<ContainerMetadata>& getContainerMetadata() const { return mContainerMetadata; }
    const std::vector<StaticModelMetadata>& getStaticModels() const { return mStaticModels; }
    const std::vector<BaseObjectIdentity>& getNonStaticIdentities() const { return mNonStaticIdentities; }
    std::set<GridId> getExteriorReferenceCellCoordinates() const {
        std::set<GridId> result;
        for (const auto& [grid, cell] : mpExteriorCell) result.insert(grid);
        return result;
    }
    const std::vector<BaseObjectIdentity>& getOtherObjectIdentities() const { return mOtherObjectIdentities; }

    ESLTexRef getLTex(long id) const {
        ESLTexRef ltx = mLandTexVec.at(id);
        if (ltx == nullptr) {
            throw std::runtime_error(
                    fmt::format("Non existent LTEX record referenced, requested {} but LTEX was not defined", id)
            );
        }
        return ltx;
    }

    ESCellRef getCell(int squX, int squY) {
        auto it = mpExteriorCell.find(GridId(squX, squY));
        if (it == mpExteriorCell.end()) {
            return nullptr;
        }
        return it->second;
    }

    const std::vector<ESCellReference>& getExteriorCellReferences(int squX, int squY) const {
        static const std::vector<ESCellReference> empty;
        auto it = mpExteriorCell.find(GridId(squX, squY));
        if (it == mpExteriorCell.end()) {
            return empty;
        }
        return it->second->getReferences();
    }

    ESLandRef getLand(int squX, int squY) {
        ESLandRef ref = mpLand[GridId(squX, squY)];
        return ref;
    }

    bool landExists(const int squX, const int squY) const {
        return mpLand.find(GridId(squX, squY)) != mpLand.end();
    }

    bool getLTexExists(int index) const {
        return mLandTex.find(index) != mLandTex.end();
    }

    const std::string& getLTexPath(int index) {
        return mLandTex[index]->getPath();
    }

    std::set<GridId> getExteriorCellCoordinates() {
        std::set<GridId> result;
        for (const auto &xCordAndCells: mpLand) {
            result.insert(xCordAndCells.first);
        }
        return result;
    }
};

#endif
