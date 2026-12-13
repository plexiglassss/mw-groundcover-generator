#include "logic/WriteControl.h"
#include "ESFile.h"

#include "EspReader.h"

void ESFile::loadFile(const std::filesystem::path &pFile, bool collectContainerMetadata, bool collectStaticModels,
    bool collectDoorModels) {
    if (!filePath.empty()) {
        throw std::runtime_error("ESFile::loadFile called twice for " + filePath.string());
    }
    filePath = pFile;

    for (auto record: EspReader(pFile)) {
        writeCheckpoint();
        if (record.type == "TES3") {
            for (auto& subRecord : record) {
                if (subRecord.type == "MAST") masters.push_back(subRecord.readEntireSubRecord<std::string>());
            }
        } else if (record.type == "LAND") {
            ESLandRef land = ESLandRef(new ESLand(ESLand::load(record)));
            mpLand[GridId(land->getLandPos().cellX, land->getLandPos().cellY)] = land;
        } else if (record.type == "CELL") {
            ESCellRef cell = ESCellRef(new ESCell(ESCell::load(record)));
            if (!cell->isInterior()) {
                const GridId grid(cell->getCellX(), cell->getCellY());
                if (auto previous = mpExteriorCell.find(grid); previous != mpExteriorCell.end())
                    cell->prependReferences(*previous->second);
                mpExteriorCell[grid] = cell;
            }
        } else if (record.type == "LTEX") {
            ESLTexRef tex = ESLTexRef(new ESLTex(ESLTex::load(record)));
            mLandTex[tex->getIndex()] = tex;
            if (tex->getIndex() >= mLandTexVec.size()) {
                mLandTexVec.resize(tex->getIndex() + 1, nullptr);
            }
            mLandTexVec[tex->getIndex()] = tex;
        } else if ((collectContainerMetadata || collectStaticModels || collectDoorModels)
            && (record.type == "CONT" || isOtherPlaceableRecordType(record.type.string()))) {
            // Parse this bounded record once even when both optional indexes
            // are requested. Their validity rules remain independent.
            const auto payload = record.readPayload();
            if (collectContainerMetadata && record.type == "CONT") {
                mContainerMetadata.push_back(parseContainerMetadata(payload));
            }
            if (collectStaticModels && record.type == "STAT") {
                auto model = parseStaticModelMetadata(payload);
                if ((record.flags & 0x20u) != 0) { model.deleted = true; model.valid = false; }
                mStaticModels.push_back(std::move(model));
            }
            if (collectDoorModels && record.type == "DOOR") {
                auto model = parseStaticModelMetadata(payload);
                if ((record.flags & 0x20u) != 0) { model.deleted = true; model.valid = false; }
                mDoorModels.push_back(std::move(model));
            }
            if ((collectContainerMetadata && record.type != "CONT")
                || (collectStaticModels && record.type != "STAT")
                || (collectDoorModels && record.type != "DOOR")) {
                auto identity = parseBaseObjectIdentity(payload);
                if (collectStaticModels && record.type != "STAT") mNonStaticIdentities.push_back(identity);
                if (collectDoorModels && record.type != "DOOR") mNonDoorIdentities.push_back(identity);
                const auto key = normalizeContainerId(identity.id);
                if (collectContainerMetadata && record.type != "CONT"
                    && (identity.ambiguous || key.empty() || key.find("flora") != std::string::npos
                        || key.find("plant") != std::string::npos)) {
                    mOtherObjectIdentities.push_back(std::move(identity));
                }
            }
        }
    }
}

GridId::GridId(const int x, const int y) : x(x), y(y) {}

GridId GridId::fromPosition(const double x, const double y) {
    return GridId(
            static_cast<int>(floor(x / 8192)),
            static_cast<int>(floor(y / 8192))
    );
}

bool GridId::operator==(const GridId& rhs) const {
    return std::tie(x, y) == std::tie(rhs.x, rhs.y);
}

bool GridId::operator!=(const GridId& rhs) const {
    return !(rhs == *this);
}

bool GridId::operator<(const GridId& rhs) const {
    return std::tie(x, y) < std::tie(rhs.x, rhs.y);
}

std::ostream& operator<<(std::ostream& os, const GridId& id) {
    os << "( " << id.x << ", " << id.y << ")";
    return os;
}