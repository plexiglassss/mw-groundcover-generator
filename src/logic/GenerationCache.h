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
            // and the shared quota ledger. Directory timestamps are not reliable
            // change tokens on every filesystem, especially on Windows.
            // If another process (or a crashed writer's stale lock) holds it,
            // skip this optional write; generation and existing reads continue.
            auto lockPath=location;
            lockPath += ".mwgc-cell-write-lock";
            if(!fs::create_directory(lockPath)){++stats.busySkips;return false;}
            struct Cleanup {fs::path path;~Cleanup(){std::error_code ec;fs::remove_all(path,ec);}} lock{lockPath};
            auto recorded=readQuota();
            bool scanned=false;
            std::uint64_t used=0;
            const auto reconcile=[&] {
                used=scanQuota();scanned=true;quotaInitialized=true;
                quotaSkipsSinceScan=0;lastQuotaScan=std::chrono::steady_clock::now();
            };
            // Each new instance reconciles files left by older releases or
            // external tools. Later cooperating writers share O(1) accounting.
            if(!quotaInitialized||!recorded)reconcile();
            else used=*recorded;
            const auto path=entryPath(key);
            std::error_code ec;const auto oldSize=fs::file_size(path,ec);
            const std::uint64_t existing=ec?0:oldSize;
            const std::uint64_t bytes=HeaderSize+key.size()+payload.size();
            const auto fits=[&] {return existing<=used&&used-existing<=diskLimit&&bytes<=diskLimit-(used-existing);};
            if(!fits()&&!scanned) {
                // Reclaim external deletions before the first capacity refusal.
                // An already-full cache rechecks at bounded intervals, instead
                // of enumerating its entire directory for every generated cell.
                ++quotaSkipsSinceScan;
                if(!quotaFull||quotaSkipsSinceScan>=64||
                    std::chrono::steady_clock::now()-lastQuotaScan>=std::chrono::seconds(5))reconcile();
            }
            if(!fits()) {
                if(scanned)publishQuota(used);
                quotaFull=true;++stats.quotaSkips;return false;
            }
            // Invalidate accounting BEFORE any checkpoint mutation. A failed or
            // interrupted write leaves the ledger absent, so the next writer
            // must reconcile actual files rather than trust an understated sum.
            fs::remove(quotaPath());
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
            publishQuota(used-existing+bytes);
            quotaFull=false;quotaSkipsSinceScan=0;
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
    bool quotaInitialized=false,quotaFull=false;
    std::size_t quotaSkipsSinceScan=0;
    std::chrono::steady_clock::time_point lastQuotaScan{};
    inline static constexpr std::array<std::uint8_t,8> QuotaMagic{'M','W','G','C','Q','T','0','1'};
    std::filesystem::path quotaPath() const {return location/".mwgc-cell-quota-v1";}
    std::optional<std::uint64_t> readQuota() const {
        try {
            // Fixed-size data and checksum: missing, truncated or damaged
            // accounting is a request to rescan, never a zero-byte estimate.
            std::error_code ec;
            const auto path=quotaPath();
            if(!std::filesystem::is_regular_file(std::filesystem::symlink_status(path,ec))||ec||
                std::filesystem::file_size(path,ec)!=32||ec)return std::nullopt;
            std::ifstream input(path,std::ios::binary);
            std::array<std::uint8_t,32> bytes{};
            if(!input.read(reinterpret_cast<char*>(bytes.data()),bytes.size())||
                input.peek()!=std::char_traits<char>::eof())return std::nullopt;
            solid_model_cache::Reader reader{bytes};const auto magic=reader.take(QuotaMagic.size());
            if(!std::equal(magic.begin(),magic.end(),QuotaMagic.begin()))return std::nullopt;
            const auto used=reader.u64();const auto checksum=reader.hash();
            if(!XXH128_isEqual(checksum,XXH3_128bits(bytes.data(),16)))return std::nullopt;
            return used;
        } catch(const std::exception&) {return std::nullopt;}
    }
    std::uint64_t scanQuota() {
        namespace fs=std::filesystem;
        std::uint64_t used=0;++stats.quotaScans;
        for(const auto& entry:fs::directory_iterator(location)) {
            writeCheckpoint();
            const auto rawName=entry.path().filename().u8string();
            const std::string name(reinterpret_cast<const char*>(rawName.data()),rawName.size());
            if(name.size()!=32+Suffix.size()||!name.ends_with(Suffix)||
                !std::all_of(name.begin(),name.begin()+32,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}))continue;
            if(!fs::is_regular_file(entry.symlink_status()))continue;
            const auto size=entry.file_size();
            if(size>std::numeric_limits<std::uint64_t>::max()-used)return std::numeric_limits<std::uint64_t>::max();
            used+=size;
        }
        return used;
    }
    void publishQuota(std::uint64_t used) const {
        namespace fs=std::filesystem;
        solid_model_cache::Writer record;
        record.bytes.insert(record.bytes.end(),QuotaMagic.begin(),QuotaMagic.end());
        record.u64(used);record.hash(record.bytes);
        const auto temporary=location/".mwgc-cell-quota.tmp";
        struct Cleanup {fs::path path;~Cleanup(){std::error_code ec;fs::remove_all(path,ec);}} cleanup{temporary};
        std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
        if(!output||!output.write(reinterpret_cast<const char*>(record.bytes.data()),record.bytes.size()))
            throw std::runtime_error("Cannot write cell quota ledger");
        output.close();
        if(!output)throw std::runtime_error("Cannot finish cell quota ledger");
        fs::rename(temporary,quotaPath());
    }
    std::filesystem::path entryPath(std::span<const std::uint8_t> key) const {
        return location/(solid_model_cache::digest(key)+std::string(Suffix));
    }
};
