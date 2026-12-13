#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ContainerMetadata.h"

struct StaticModelMetadata {
    std::string id;
    std::string model;
    bool valid = false;
    bool deleted = false;
    bool ambiguous = false;
    std::vector<std::string> candidateIds;
};

StaticModelMetadata parseStaticModelMetadata(std::span<const std::uint8_t> payload);

// Retain negative winners. A later invalid/deleted STAT must never reveal the
// model from an older definition; cross-type names are not safe STAT evidence.
class StaticModelMetadataIndex {
    std::map<std::string, StaticModelMetadata> entries;
    std::set<std::string> nonStaticIds;
public:
    void apply(StaticModelMetadata metadata);
    void markNonStatic(const BaseObjectIdentity& identity);
    const std::string* find(const std::string& id) const;
};
