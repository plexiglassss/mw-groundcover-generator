#pragma once

#include <utility>

#include "esp/ESFile.h"
#include "esp/EspReader.h"
#include "esp/StaticModelMetadata.h"
#include "logic/WriteControl.h"

// A placement-only index must be fed in the original selected-file order.
// It is separate from the world's collision metadata: groundcover definitions
// may describe a chosen ObjectId without contributing terrain or blockers.
inline void applyPlacementModels(const ESFile& file, StaticModelMetadataIndex& index) {
    for (const auto& model : file.getStaticModels()) {
        writeCheckpoint();
        index.apply(model);
    }
    for (const auto& identity : file.getNonStaticIdentities()) {
        writeCheckpoint();
        index.markNonStatic(identity);
    }
}

// Use only for excluded input files when ObjectId placement models are needed.
// EspReader checks outer record lengths. Unrelated payloads, including entire
// CELL/LAND/LTEX records, are skipped without parsing or allocating their data.
inline void loadPlacementModels(const std::filesystem::path& path, StaticModelMetadataIndex& index) {
    for (auto record : EspReader(path)) {
        writeCheckpoint();
        if (record.type == "STAT") {
            auto model = parseStaticModelMetadata(record.readPayload());
            if ((record.flags & 0x20u) != 0) {
                model.deleted = true;
                model.valid = false;
            }
            index.apply(std::move(model));
        } else if (record.type == "CONT" || isOtherPlaceableRecordType(record.type.string())) {
            index.markNonStatic(parseBaseObjectIdentity(record.readPayload()));
        }
    }
}
