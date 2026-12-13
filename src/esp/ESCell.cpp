#include "logic/WriteControl.h"
#include "ESCell.h"

#include <algorithm>

std::optional<std::string> emptyStringToEmptyOptional(const std::string& s) {
    if (s.empty()) {
        return std::nullopt;
    }
    return s;
}

ESCell ESCell::load(EspReader::Record& record) {
    ESCell cell;
    ESCellReference* currentReference = nullptr;
    std::optional<uint32_t> movedNumber;
    std::optional<std::array<int32_t, 2>> movedTarget;
    bool startedReferences = false;

    for (auto &subRecord: record) {
        writeCheckpoint();
        if (subRecord.type == "MVRF") {
            startedReferences = true;
            currentReference = nullptr;
            movedNumber.reset();
            movedTarget.reset();
            if (subRecord.length == sizeof(uint32_t)) movedNumber = subRecord.read<uint32_t>();
        } else if (subRecord.type == "CNDT" && movedNumber && !currentReference) {
            if (subRecord.length == sizeof(int32_t) * 2)
                movedTarget = subRecord.readEntireSubRecord<std::array<int32_t, 2>>();
        } else if (subRecord.type == "FRMR") {
            startedReferences = true;
            currentReference = nullptr;
            if (subRecord.length == sizeof(uint32_t)) {
                auto& ref = cell.references.emplace_back();
                ref.reference = subRecord.read<uint32_t>();
                if (movedNumber && *movedNumber == ref.reference) ref.movedTarget = movedTarget;
                currentReference = &ref;
            }
            movedNumber.reset();
            movedTarget.reset();
        } else if (subRecord.type == "NAM0" && startedReferences) {
            currentReference = nullptr;
        } else if (currentReference != nullptr) {
            if (subRecord.type == "NAME") {
                currentReference->name = subRecord.readEntireSubRecord<std::string>();
            } else if (subRecord.type == "DELE") {
                currentReference->deleted = true;
            } else if (subRecord.type == "DATA" && subRecord.length == sizeof(ESCellReferencePosition)) {
                currentReference->position = subRecord.readEntireSubRecord<ESCellReferencePosition>();
            } else if (subRecord.type == "XSCL") {
                currentReference->scale = 1.0f;
                if (subRecord.length == sizeof(float)) {
                    const float scale = subRecord.readEntireSubRecord<float>();
                    if (std::isfinite(scale)) currentReference->scale = std::clamp(scale, 0.5f, 2.0f);
                }
            }
        } else if (startedReferences) {
            // Cell metadata precedes FRMR/MVRF; never read reference DATA as a cell header.
            continue;
        } else if (subRecord.type == "DATA") {
            cell.data = subRecord.read<CellData>();
        } else if (subRecord.type == "NAME") {
            cell.cellName = emptyStringToEmptyOptional(subRecord.readEntireSubRecord<std::string>());
        } else if (subRecord.type == "RGNN") {
            cell.region = subRecord.readEntireSubRecord<std::string>();
        }
    }

    return cell;
}
