#include "StaticModelMetadata.h"

#include <algorithm>
#include <utility>

namespace {
std::uint32_t uint32(std::span<const std::uint8_t> bytes) {
    return std::uint32_t(bytes[0]) | (std::uint32_t(bytes[1]) << 8)
        | (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
}

std::string boundedString(std::span<const std::uint8_t> bytes) {
    return {bytes.begin(), std::find(bytes.begin(), bytes.end(), std::uint8_t(0))};
}
}

StaticModelMetadata parseStaticModelMetadata(std::span<const std::uint8_t> payload) {
    StaticModelMetadata result;
    bool malformed = false;
    bool hasName = false;
    bool hasModel = false;
    for (std::size_t offset = 0; offset < payload.size();) {
        if (payload.size() - offset < 8) { malformed = true; break; }
        const std::string_view type(reinterpret_cast<const char*>(payload.data() + offset), 4);
        const auto length = uint32(payload.subspan(offset + 4, 4));
        offset += 8;
        if (length > payload.size() - offset) { malformed = true; break; }
        const auto data = payload.subspan(offset, length);
        offset += length;
        if (type == "NAME") {
            auto id = boundedString(data);
            const auto key = normalizeContainerId(id);
            if (!key.empty() && std::find(result.candidateIds.begin(), result.candidateIds.end(), key) == result.candidateIds.end())
                result.candidateIds.push_back(key);
            if (hasName) {
                malformed = true;
                if (normalizeContainerId(result.id) != key) result.ambiguous = true;
            }
            hasName = true;
            result.id = std::move(id);
            if (key.empty()) malformed = true;
        } else if (type == "MODL") {
            if (hasModel) malformed = true;
            hasModel = true;
            result.model = boundedString(data);
            if (result.model.empty()) malformed = true;
        } else if (type == "DELE") {
            result.deleted = true;
        }
    }
    result.valid = !malformed && !result.ambiguous && !result.deleted && hasName && hasModel;
    return result;
}

void StaticModelMetadataIndex::apply(StaticModelMetadata metadata) {
    const auto key = normalizeContainerId(metadata.id);
    if (metadata.ambiguous) {
        if (!key.empty() && std::find(metadata.candidateIds.begin(), metadata.candidateIds.end(), key) == metadata.candidateIds.end())
            metadata.candidateIds.push_back(key);
        for (const auto& candidate : metadata.candidateIds) {
            auto negative = metadata;
            negative.id = candidate;
            negative.valid = false;
            entries.insert_or_assign(normalizeContainerId(candidate), std::move(negative));
        }
    } else if (!key.empty()) {
        entries.insert_or_assign(key, std::move(metadata));
    }
}

void StaticModelMetadataIndex::markNonStatic(const BaseObjectIdentity& identity) {
    const auto key = normalizeContainerId(identity.id);
    if (!key.empty()) nonStaticIds.insert(key);
    for (const auto& id : identity.candidateIds) {
        const auto candidate = normalizeContainerId(id);
        if (!candidate.empty()) nonStaticIds.insert(candidate);
    }
}

const std::string* StaticModelMetadataIndex::find(const std::string& id) const {
    const auto key = normalizeContainerId(id);
    if (nonStaticIds.contains(key)) return nullptr;
    const auto it = entries.find(key);
    if (it == entries.end() || !it->second.valid || it->second.deleted) return nullptr;
    return &it->second.model;
}
