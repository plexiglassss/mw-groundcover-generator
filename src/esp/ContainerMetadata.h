#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Only the CONT metadata needed by the optional organic-plant exemption.
// A negative entry must be retained so an override cannot reveal older metadata.
struct ContainerMetadata {
    std::string id;
    std::string model;
    std::uint32_t flags = 0;
    bool deleted = false;
    bool valid = false;
    bool ambiguousIdentity = false;
    // Nonempty normalized NAMEs recovered within this bounded record. When
    // NAMEs conflict, retain a negative entry for every possible affected ID.
    std::vector<std::string> candidateIds;
};

struct BaseObjectIdentity {
    std::string id;
    bool ambiguous = false;
    std::vector<std::string> candidateIds;
};

std::string normalizeContainerId(std::string_view id);

// Parses a bounded CONT payload, never a following record. Malformed metadata
// keeps any recoverable NAME but is never evidence for a plant exemption.
ContainerMetadata parseContainerMetadata(std::span<const std::uint8_t> payload);
BaseObjectIdentity parseBaseObjectIdentity(std::span<const std::uint8_t> payload);
bool isOtherPlaceableRecordType(std::string_view type);

class ContainerMetadataIndex {
    std::map<std::string, ContainerMetadata> entries;
    std::set<std::string> otherObjectIds;
    std::size_t unidentifiedRecordCount = 0;
    std::size_t ambiguousRecordCount = 0;
public:
    // Call in file/load order, including deleted, nonorganic and malformed CONTs.
    void apply(ContainerMetadata metadata);
    // Cross-type duplicates are ambiguous: never infer which game type wins.
    void markOtherObject(BaseObjectIdentity identity);
    const ContainerMetadata* find(std::string_view id) const;

    // Diagnostics only: these records never disable unrelated valid IDs.
    bool hasUnidentifiedRecord() const { return unidentifiedRecordCount != 0 || ambiguousRecordCount != 0; }
    std::size_t getUnidentifiedRecordCount() const { return unidentifiedRecordCount; }
    std::size_t getAmbiguousRecordCount() const { return ambiguousRecordCount; }
    std::size_t size() const { return entries.size(); }
};
