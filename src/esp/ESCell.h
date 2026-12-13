#ifndef _ESCELL_H_
#define _ESCELL_H_

#include <memory>
#include <fstream>
#include <string>
#include <vector>
#include <optional>
#include <cmath>
#include <cstdint>
#include <limits>
#include <array>

#include "EspReader.h"

class ESCell;

typedef std::shared_ptr<ESCell> ESCellRef;

struct ESCellReferencePosition {
    float x = NAN;
    float y = NAN;
    float z = NAN;
    float xrot = NAN;
    float yrot = NAN;
    float zrot = NAN;
};

struct ESCellReference {
    uint32_t reference = 0;
    bool deleted = false;
    std::optional<std::array<int32_t, 2>> movedTarget;
    std::string name;
    ESCellReferencePosition position;
    // OpenMW clamps finite XSCL values to0.5..2. Missing, malformed-size or
    // nonfinite values conservatively retain full clearance through scale1.
    float scale = 1.0f;
};

struct CellData {
    uint32_t flags = 0;
    int32_t gridX = std::numeric_limits<int32_t>::max();
    int32_t gridY = std::numeric_limits<int32_t>::max();
};

class ESCell {
private:
    std::optional<std::string> cellName;
    std::optional<std::string> region;
    CellData data;
    std::vector<ESCellReference> references;
public:
    const std::optional<std::string>& getRegn() const { return region; }
    const std::optional<std::string>& getCellName() const { return cellName; }
    bool isInterior() const { return ((data.flags & 0x01) != 0); }
    int32_t getCellX() const { return data.gridX; }
    int32_t getCellY() const { return data.gridY; }
    const std::vector<ESCellReference>& getReferences() const { return references; }

    void prependReferences(const ESCell& previous) {
        references.insert(references.begin(), previous.references.begin(), previous.references.end());
    }
    static ESCell load(EspReader::Record& record);
};

#endif
