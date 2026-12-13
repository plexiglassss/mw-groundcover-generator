#include "ContainerMetadata.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {
std::uint32_t readUint32(std::span<const std::uint8_t> bytes) {
    return std::uint32_t(bytes[0]) | (std::uint32_t(bytes[1]) << 8)
        | (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
}

bool readMetadataString(std::span<const std::uint8_t> bytes, std::string& result) {
    if (bytes.empty()) {
        result.clear();
        return false;
    }
    const auto terminator = std::find(bytes.begin(), bytes.end(), std::uint8_t(0));
    result.assign(bytes.begin(), terminator);
    // Match OpenMW's bounded ESMReader::getStringView: read at most the
    // subrecord length, stop at the first NUL, and accept a missing terminator.
    // An empty required NAME or MODL is still not evidence for an exemption.
    return !result.empty();
}
}

std::string normalizeContainerId(std::string_view id) {
    std::string result(id.substr(0, id.find('\0')));
    for (auto& c: result) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return result;
}

namespace {
ContainerMetadata parseMetadata(std::span<const std::uint8_t> payload, bool container) {
    ContainerMetadata result;
    bool malformed = false;
    bool hasName = false;
    bool hasModel = false;
    bool hasFlags = false;
    bool hasWeight = false;
    std::size_t offset = 0;
    while (offset < payload.size()) {
        if (payload.size() - offset < 8) {
            malformed = true;
            break;
        }
        const std::string_view type(reinterpret_cast<const char*>(payload.data() + offset), 4);
        const auto length = readUint32(payload.subspan(offset + 4, 4));
        offset += 8;
        if (length > payload.size() - offset) {
            malformed = true;
            break;
        }
        const auto data = payload.subspan(offset, length);
        offset += length;
        if (type == "NAME") {
            std::string name;
            const bool validName = readMetadataString(data, name);
            const auto key = normalizeContainerId(name);
            if (!key.empty() && std::find(result.candidateIds.begin(), result.candidateIds.end(), key)
                == result.candidateIds.end()) {
                result.candidateIds.push_back(key);
            }
            if (hasName && normalizeContainerId(result.id) != normalizeContainerId(name))
                result.ambiguousIdentity = true;
            if (hasName) malformed = true;
            hasName = true;
            result.id = std::move(name);
            if (!validName) malformed = true;
        } else if (container && type == "MODL") {
            if (hasModel) malformed = true;
            hasModel = true;
            if (!readMetadataString(data, result.model)) malformed = true;
        } else if (container && type == "FLAG") {
            if (hasFlags || data.size() != 4) malformed = true;
            hasFlags = true;
            if (data.size() == 4) result.flags = readUint32(data);
        } else if (container && type == "CNDT") {
            if (hasWeight || data.size() != 4) malformed = true;
            hasWeight = true;
            // Capacity/weight is not a physical-size measure and is not used.
        } else if (container && type == "DELE") {
            result.deleted = true;
        }
    }
    // Match OpenMW's CONT FLAG validation (Organic=1, Respawn=2, required=8).
    const bool validFlags = (result.flags & 8u) != 0 && (result.flags & 0xf4u) == 0;
    result.valid = !malformed && hasName && hasModel && hasFlags && hasWeight && validFlags;
    return result;
}
}

ContainerMetadata parseContainerMetadata(std::span<const std::uint8_t> payload) {
    return parseMetadata(payload, true);
}

BaseObjectIdentity parseBaseObjectIdentity(std::span<const std::uint8_t> payload) {
    auto metadata = parseMetadata(payload, false);
    return {std::move(metadata.id), metadata.ambiguousIdentity, std::move(metadata.candidateIds)};
}

bool isOtherPlaceableRecordType(std::string_view type) {
    // ESM3 placeable base types; do not confuse e.g. SCPT/LTEX IDs with objects.
    static constexpr std::array<std::string_view, 19> types = {
        "ACTI", "ALCH", "APPA", "ARMO", "BOOK", "CLOT", "CREA", "DOOR", "INGR",
        "LEVC", "LEVI", "LIGH", "LOCK", "MISC", "NPC_", "PROB", "REPA", "STAT", "WEAP"
    };
    return std::find(types.begin(), types.end(), type) != types.end();
}

void ContainerMetadataIndex::apply(ContainerMetadata metadata) {
    const auto key = normalizeContainerId(metadata.id);
    if (metadata.ambiguousIdentity) {
        ++ambiguousRecordCount;
        // A malformed record can affect only the IDs actually recovered from
        // it. Keep each one negative until a later same-ID CONT replaces it.
        // Include id as well for callers constructing metadata directly.
        if (!key.empty() && std::find(metadata.candidateIds.begin(), metadata.candidateIds.end(), key)
            == metadata.candidateIds.end()) {
            metadata.candidateIds.push_back(key);
        }
        bool hasRecoveredId = false;
        for (const auto& candidate: metadata.candidateIds) {
            const auto candidateKey = normalizeContainerId(candidate);
            if (candidateKey.empty()) continue;
            auto negative = metadata;
            negative.id = candidateKey;
            negative.valid = false;
            entries.insert_or_assign(candidateKey, std::move(negative));
            hasRecoveredId = true;
        }
        if (!hasRecoveredId) ++unidentifiedRecordCount;
        return;
    }
    if (key.empty()) {
        // An unnamed record cannot override any known nonempty object ID.
        // Count it for the run log without poisoning unrelated plants.
        ++unidentifiedRecordCount;
        return;
    }
    entries.insert_or_assign(key, std::move(metadata));
}

void ContainerMetadataIndex::markOtherObject(BaseObjectIdentity identity) {
    const auto key = normalizeContainerId(identity.id);
    if (identity.ambiguous) ++ambiguousRecordCount;
    if (!key.empty()) identity.candidateIds.push_back(key);
    bool hasRecoveredId = false;
    for (const auto& candidate: identity.candidateIds) {
        const auto candidateKey = normalizeContainerId(candidate);
        if (candidateKey.empty()) continue;
        hasRecoveredId = true;
        if (candidateKey.find("flora") != std::string::npos || candidateKey.find("plant") != std::string::npos) {
            // Preserve cross-type protection across history. OpenMW keeps
            // separate typed stores; last file alone cannot resolve a collision.
            otherObjectIds.insert(candidateKey);
        }
    }
    if (!hasRecoveredId) ++unidentifiedRecordCount;
}

const ContainerMetadata* ContainerMetadataIndex::find(std::string_view id) const {
    const auto key = normalizeContainerId(id);
    if (otherObjectIds.contains(key)) return nullptr;
    const auto found = entries.find(key);
    return found == entries.end() ? nullptr : &found->second;
}
