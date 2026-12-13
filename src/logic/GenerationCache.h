// SPDX-License-Identifier: MIT
#pragma once
#include "SolidModelCache.h"

// Opaque cell checkpoints. The caller owns semantic dependency binding and
// payload decoding: include every input (and incoming RNG state) which can
// affect a cell. This class checks whole-key identity and transport integrity;
// it never treats hashes, timestamps or a successfully decoded payload as
// evidence that the caller supplied a complete dependency key.
// This object is used by the serial coordinator, not worker threads.
class GenerationCache {
public:
    struct Stats {
        std::size_t hits=0,misses=0,invalid=0,writes=0,writeFailures=0,quotaSkips=0,busySkips=0,quotaScans=0;
    };
    static constexpr std::size_t MaxKeyBytes=512u*1024u;
    static constexpr std::size_t MaxPayloadBytes=32u*1024u*1024u;
    static constexpr std::uint64_t MaxDiskBytes=2ull*1024ull*1024ull*1024ull;
    // The smaller explicit budget is useful for embedded callers and tests;
    // production defaults to 2 GiB and cannot raise this class's hard ceiling.
    explicit GenerationCache(std::uint64_t diskBudget=MaxDiskBytes)
        : diskLimit(std::min(diskBudget,MaxDiskBytes)) {
        try {
            const auto* disabled=std::getenv("MWGC_DISABLE_CELL_CACHE");
            if(disabled&&*disabled&&std::string(disabled)!="0")return;
            location=solid_model_cache::environmentPath("MWGC_CELL_CACHE_DIR",L"MWGC_CELL_CACHE_DIR");
            if(!location.empty())location=std::filesystem::absolute(location);
            else {const auto base=solid_model_cache::userCacheRoot();if(!base.empty())location=base/"cells-v1";}
        } catch(const std::exception&) {location.clear();}
    }
    const std::filesystem::path& directory() const {return location;}
    const Stats& statistics() const {return stats;}
    std::optional<std::vector<std::uint8_t>> load(std::span<const std::uint8_t> key) {
        namespace fs=std::filesystem;
        if(location.empty()||key.empty()||key.size()>MaxKeyBytes)return std::nullopt;
        writeCheckpoint();
        try {
            const auto path=entryPath(key);
            std::error_code ec;const auto size=fs::file_size(path,ec);
            if(ec){++stats.misses;return std::nullopt;}
            if(size<HeaderSize||size>HeaderSize+MaxKeyBytes+MaxPayloadBytes)throw std::runtime_error("Invalid cell cache size");
            std::ifstream input(path,std::ios::binary);
            if(!input)throw std::runtime_error("Unreadable cell cache");
            std::array<std::uint8_t,HeaderSize> header{};
            if(!input.read(reinterpret_cast<char*>(header.data()),header.size()))throw std::runtime_error("Truncated cell cache header");
            solid_model_cache::Reader h{header};const auto magic=h.take(Magic.size());
            if(!std::equal(magic.begin(),magic.end(),Magic.begin())||h.u32()!=Schema)throw std::runtime_error("Stale cell cache format");
            const auto keySize=h.u64(),payloadSize=h.u64();
            const auto keyHash=h.hash(),payloadHash=h.hash();
            if(keySize!=key.size()||payloadSize>MaxPayloadBytes||size!=HeaderSize+keySize+payloadSize||
                !XXH128_isEqual(keyHash,XXH3_128bits(key.data(),key.size())))throw std::runtime_error("Stale cell cache key");
            std::array<std::uint8_t,65536> chunk{};
            for(std::size_t at=0;at<key.size();) {
                writeCheckpoint();const auto length=std::min(chunk.size(),key.size()-at);
                if(!input.read(reinterpret_cast<char*>(chunk.data()),static_cast<std::streamsize>(length))||
                    !std::equal(chunk.begin(),chunk.begin()+static_cast<std::ptrdiff_t>(length),key.begin()+static_cast<std::ptrdiff_t>(at)))throw std::runtime_error("Cell cache key bytes differ");
                at+=length;
            }
            std::vector<std::uint8_t> payload(static_cast<std::size_t>(payloadSize));
            for(std::size_t at=0;at<payload.size();) {
                writeCheckpoint();const auto length=std::min<std::size_t>(65536,payload.size()-at);
                if(!input.read(reinterpret_cast<char*>(payload.data()+at),static_cast<std::streamsize>(length)))throw std::runtime_error("Truncated cell cache payload");
                at+=length;
            }
            if(input.peek()!=std::char_traits<char>::eof()||!XXH128_isEqual(payloadHash,XXH3_128bits(payload.data(),payload.size())))throw std::runtime_error("Corrupt cell cache payload");
            ++stats.hits;return payload;
        } catch(const std::exception&) {++stats.invalid;++stats.misses;return std::nullopt;}
    }
    bool store(std::span<const std::uint8_t> key,std::span<const std::uint8_t> payload) {
        namespace fs=std::filesystem;
        if(location.empty()||key.empty()||key.size()>MaxKeyBytes||payload.size()>MaxPayloadBytes)return false;
        writeCheckpoint();
        try {
            fs::create_directories(location);
            // Nonblocking cross-process writer exclusion protects publication
            // and quota accounting. A directory timestamp invalidates the local
            // quota snapshot after other writers' atomic renames/additions or
            // user deletions. It is only an optimization for disk accounting;
            // source identity and payload integrity never depend on mtimes.
            // If another process (or a crashed writer's stale lock) holds it,
            // skip this optional write; generation and existing reads continue.
            auto lockPath=location;
            lockPath += ".mwgc-cell-write-lock"; // sibling: no spurious cache-directory mtime change
            if(!fs::create_directory(lockPath)){++stats.busySkips;return false;}
            struct Cleanup {fs::path path;~Cleanup(){std::error_code ec;fs::remove_all(path,ec);}} lock{lockPath};
            const auto directoryTime=fs::last_write_time(location);
            if(!quotaTimestamp || *quotaTimestamp!=directoryTime) {
                std::uint64_t used=0;
                ++stats.quotaScans;
                for(const auto& entry:fs::directory_iterator(location)) {
                    writeCheckpoint();
                    const auto rawName=entry.path().filename().u8string();
                    const std::string name(reinterpret_cast<const char*>(rawName.data()),rawName.size());
                    if(name.size()!=32+Suffix.size()||!name.ends_with(Suffix)||
                        !std::all_of(name.begin(),name.begin()+32,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}))continue;
                    if(!fs::is_regular_file(entry.symlink_status()))continue;
                    const auto size=entry.file_size();
                    if(size>diskLimit-used){used=diskLimit+1;break;}
                    used+=size;
                }
                quotaBytes=used;quotaTimestamp=directoryTime;
            }
            const auto used=quotaBytes;
            if(used>diskLimit){++stats.quotaSkips;return false;}
            const auto path=entryPath(key);
            std::error_code ec;const auto oldSize=fs::file_size(path,ec);
            const std::uint64_t existing=ec?0:oldSize;
            const std::uint64_t bytes=HeaderSize+key.size()+payload.size();
            if(existing>used||bytes>diskLimit-(used-existing)){++stats.quotaSkips;return false;}
            solid_model_cache::Writer header;
            header.bytes.insert(header.bytes.end(),Magic.begin(),Magic.end());header.u32(Schema);
            header.u64(key.size());header.u64(payload.size());header.hash(key);header.hash(payload);
            const auto temporary=location/".mwgc-cell-checkpoint.tmp";
            Cleanup temporaryCleanup{temporary};
            std::ofstream out(temporary,std::ios::binary|std::ios::trunc);
            if(!out)throw std::runtime_error("Cannot create cell cache temporary file");
            const auto emit=[&](std::span<const std::uint8_t> bytes) {
                for(std::size_t at=0;at<bytes.size();) {
                    writeCheckpoint();const auto length=std::min<std::size_t>(65536,bytes.size()-at);
                    out.write(reinterpret_cast<const char*>(bytes.data()+at),static_cast<std::streamsize>(length));
                    if(!out)throw std::runtime_error("Cannot write cell cache");
                    at+=length;
                }
            };
            emit(header.bytes);emit(key);emit(payload);out.close();
            if(!out)throw std::runtime_error("Cannot finish cell cache");
            writeCheckpoint();fs::rename(temporary,path);
            quotaBytes=used-existing+bytes;
            quotaTimestamp=fs::last_write_time(location);
            ++stats.writes;return true;
        } catch(const std::exception&) {++stats.writeFailures;return false;}
    }
private:
    inline static constexpr std::uint32_t Schema=1;
    inline static constexpr std::array<std::uint8_t,12> Magic{'M','W','G','C','C','E','L','L','0','1','6',0};
    inline static constexpr std::string_view Suffix="-1.mwgc-cell";
    inline static constexpr std::size_t HeaderSize=Magic.size()+4+8+8+16+16;
    const std::uint64_t diskLimit;
    std::filesystem::path location;
    Stats stats;
    std::uint64_t quotaBytes=0;
    std::optional<std::filesystem::file_time_type> quotaTimestamp;
    std::filesystem::path entryPath(std::span<const std::uint8_t> key) const {
        return location/(solid_model_cache::digest(key)+std::string(Suffix));
    }
};
