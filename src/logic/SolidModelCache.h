// SPDX-License-Identifier: MIT
#pragma once

// Private content-addressed cache for the validated output of parseSolidModel.
// This cache never establishes resource precedence: callers first resolve the
// current VFS winner and read its bytes. Those entire bytes must also match the
// stored source before any geometry is reused. Bump Schema whenever the parser,
// geometric interpretation or serialization below changes. Derived acceleration
// structures are intentionally rebuilt from validated raw geometry.
#include "SolidGeometry.h"
#include "WriteControl.h"
#include <xxhash.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace solid_model_cache {
namespace fs = std::filesystem;
inline constexpr std::uint32_t Schema = 1; // Solid parser 0.6.16, raw model layout v1.
inline constexpr std::array<std::uint8_t, 12> Magic{'M','W','G','C','M','E','S','H','0','1','6',0};
inline constexpr std::size_t MaxSource = 64u * 1024u * 1024u; // parser's own bound
inline constexpr std::size_t MaxTriangles = 1000000;
inline constexpr std::size_t MaxParts = 200000; // both explicit + visual traversals
inline constexpr std::size_t MaxPayload = 1 + 2 * 25 + 4 + MaxTriangles * 36 + 4 + MaxParts * 33;
inline constexpr std::size_t HeaderSize = Magic.size() + 4 + 4 + 8 + 8 + 16 + 16;

struct Stats {
    std::size_t memoryHits = 0;
    std::size_t persistentHits = 0;
    std::size_t persistentMisses = 0;
    std::size_t invalidEntries = 0;
    std::size_t writes = 0;
    std::size_t writeFailures = 0;
    std::size_t parsed = 0;
};

inline std::string digest(std::span<const std::uint8_t> bytes) {
    const auto h = XXH3_128bits(bytes.data(), bytes.size());
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(16) << h.high64 << std::setw(16) << h.low64;
    return out.str();
}
inline std::string sourceFingerprint(std::span<const std::uint8_t> bytes) {
    return std::to_string(bytes.size()) + ":" + digest(bytes);
}
inline std::uint32_t mode(bool allowVisualFallback, bool includeVisualWithCollision) {
    return (allowVisualFallback ? 1u : 0u) | (includeVisualWithCollision ? 2u : 0u);
}

inline fs::path environmentPath(const char* narrowName, const wchar_t* wideName) {
#ifdef _WIN32
    const auto* value = _wgetenv(wideName);
    return value && *value ? fs::path(value) : fs::path{};
#else
    (void)wideName;
    const auto* value = std::getenv(narrowName);
    return value && *value ? fs::path(value) : fs::path{};
#endif
}
inline fs::path userCacheRoot() {
#ifdef _WIN32
    auto base = environmentPath("LOCALAPPDATA", L"LOCALAPPDATA");
    return base.empty() ? fs::path{} : base / "MWGroundcoverGenerator" / "Cache";
#else
    auto base = environmentPath("XDG_CACHE_HOME", L"XDG_CACHE_HOME");
    if (!base.empty() && !base.is_absolute()) base.clear();
    if (base.empty()) {
        base = environmentPath("HOME", L"HOME");
        if (base.empty()) return {};
#ifdef __APPLE__
        base /= "Library/Caches";
#else
        base /= ".cache";
#endif
    }
    return base / "MWGroundcoverGenerator";
#endif
}
inline fs::path defaultDirectory() {
    const auto* disabled = std::getenv("MWGC_DISABLE_MODEL_CACHE");
    if (disabled && *disabled && std::string(disabled) != "0") return {};
    if (auto custom = environmentPath("MWGC_MODEL_CACHE_DIR", L"MWGC_MODEL_CACHE_DIR"); !custom.empty())
        return fs::absolute(custom);
    const auto base = userCacheRoot();
    return base.empty() ? fs::path{} : base / "models-v1";
}

struct Writer {
    std::vector<std::uint8_t> bytes;
    void u8(std::uint8_t n) { bytes.push_back(n); }
    void u32(std::uint32_t n) { for (int i=0;i<4;++i) u8(static_cast<std::uint8_t>(n>>(8*i))); }
    void u64(std::uint64_t n) { for (int i=0;i<8;++i) u8(static_cast<std::uint8_t>(n>>(8*i))); }
    void number(float f) { u32(std::bit_cast<std::uint32_t>(f)); }
    void point(Vector3 v) { number(v.x); number(v.y); number(v.z); }
    void bounds(const SolidBounds& b) { u8(b.valid ? 1 : 0); point(b.min); point(b.max); }
    void hash(std::span<const std::uint8_t> content) {
        const auto h=XXH3_128bits(content.data(),content.size());u64(h.low64);u64(h.high64);
    }
};
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t at=0;
    std::size_t remaining() const { return bytes.size()-at; }
    std::span<const std::uint8_t> take(std::size_t n) {
        if (n>remaining()) throw std::runtime_error("Truncated model cache");
        auto result=bytes.subspan(at,n);at+=n;return result;
    }
    std::uint8_t u8() { return take(1)[0]; }
    std::uint32_t u32() { const auto b=take(4);return std::uint32_t(b[0])|(std::uint32_t(b[1])<<8)|(std::uint32_t(b[2])<<16)|(std::uint32_t(b[3])<<24); }
    std::uint64_t u64() { const auto lo=u32();const auto hi=u32();return std::uint64_t(lo)|(std::uint64_t(hi)<<32); }
    float number() { const auto n=std::bit_cast<float>(u32());if (!std::isfinite(n)) throw std::runtime_error("Nonfinite model cache geometry");return n; }
    Vector3 point() { const float x=number(),y=number(),z=number();return {x,y,z}; }
    SolidBounds bounds() {
        const auto valid=u8();if(valid>1)throw std::runtime_error("Invalid model cache bounds flag");
        const auto a=point(),b=point();
        if (valid && (a.x>b.x||a.y>b.y||a.z>b.z)) throw std::runtime_error("Inverted model cache bounds");
        return {a,b,valid!=0};
    }
    XXH128_hash_t hash() { const auto lo=u64(),hi=u64();return {lo,hi}; }
};
inline void include(SolidBounds& b, Vector3 p) {
    if (!b.valid) {b={p,p,true};return;}
    b.min.x=std::min(b.min.x,p.x);b.min.y=std::min(b.min.y,p.y);b.min.z=std::min(b.min.z,p.z);
    b.max.x=std::max(b.max.x,p.x);b.max.y=std::max(b.max.y,p.y);b.max.z=std::max(b.max.z,p.z);
}
inline bool sameBounds(const SolidBounds& a,const SolidBounds& b) {
    return a.valid==b.valid && (!a.valid || (a.min.x==b.min.x&&a.min.y==b.min.y&&a.min.z==b.min.z&&a.max.x==b.max.x&&a.max.y==b.max.y&&a.max.z==b.max.z));
}
inline void validateModel(const SolidModel& model, std::uint32_t parseMode) {
    const auto& triangles=model.collisionTriangles;
    if (triangles.size()>MaxTriangles || model.collisionParts.size()>MaxParts)
        throw std::runtime_error("Model cache geometry exceeds parser limits");
    if (model.includesVisualSurface && parseMode==0)
        throw std::runtime_error("Model cache changes explicit-collision mode");
    if (model.usesVisualFallback && (!model.includesVisualSurface||model.hasExplicitCollision||triangles.empty()))
        throw std::runtime_error("Inconsistent model cache flags");
    if (model.includesVisualSurface && !model.visualBoundsReliable)
        throw std::runtime_error("Animated visual geometry in model cache");
    SolidBounds all;
    std::size_t next=0;
    for (const auto& part:model.collisionParts) {
        writeCheckpoint();
        if (!part.triangleCount || part.firstTriangle!=next || part.triangleCount>triangles.size()-next)
            throw std::runtime_error("Invalid model cache collision partition");
        SolidBounds actual;
        for (std::size_t i=next;i<next+part.triangleCount;++i) {
            if ((i&1023)==0) writeCheckpoint();
            const auto& t=triangles[i];
            for (const auto& p:{t.a,t.b,t.c}) {
                if (!std::isfinite(p.x)||!std::isfinite(p.y)||!std::isfinite(p.z))
                    throw std::runtime_error("Nonfinite model cache triangle");
                include(actual,p);include(all,p);
            }
        }
        if (!sameBounds(actual,part.bounds)) throw std::runtime_error("Inconsistent model cache part bounds");
        next+=part.triangleCount;
    }
    if (next!=triangles.size() || !sameBounds(all,model.collisionBounds))
        throw std::runtime_error("Inconsistent model cache geometry bounds");
}
inline std::vector<std::uint8_t> serialize(const SolidModel& model,std::uint32_t parseMode) {
    validateModel(model,parseMode);
    Writer out;
    out.bytes.reserve(1+50+4+model.collisionTriangles.size()*36+4+model.collisionParts.size()*33);
    out.u8((model.hasExplicitCollision?1:0)|(model.usesVisualFallback?2:0)|(model.includesVisualSurface?4:0)|(model.visualBoundsReliable?8:0));
    out.bounds(model.collisionBounds);out.bounds(model.visualBounds);
    out.u32(static_cast<std::uint32_t>(model.collisionTriangles.size()));
    std::size_t i=0;
    for(const auto& t:model.collisionTriangles) {if((i++&1023)==0)writeCheckpoint();out.point(t.a);out.point(t.b);out.point(t.c);}
    out.u32(static_cast<std::uint32_t>(model.collisionParts.size()));
    for(const auto& p:model.collisionParts) {out.bounds(p.bounds);out.u32(static_cast<std::uint32_t>(p.firstTriangle));out.u32(static_cast<std::uint32_t>(p.triangleCount));}
    return out.bytes;
}
inline SolidModel deserialize(std::span<const std::uint8_t> payload,std::uint32_t parseMode) {
    Reader in{payload};SolidModel model;
    const auto flags=in.u8();if(flags&~15u)throw std::runtime_error("Invalid model cache flags");
    model.hasExplicitCollision=flags&1;model.usesVisualFallback=flags&2;model.includesVisualSurface=flags&4;model.visualBoundsReliable=flags&8;
    model.collisionBounds=in.bounds();model.visualBounds=in.bounds();
    const auto count=in.u32();
    if(count>MaxTriangles||count>in.remaining()/36)throw std::runtime_error("Invalid model cache triangle count");
    model.collisionTriangles.reserve(count);
    for(std::uint32_t i=0;i<count;++i) {if((i&1023)==0)writeCheckpoint();const auto a=in.point(),b=in.point(),c=in.point();model.collisionTriangles.push_back({a,b,c});}
    const auto parts=in.u32();
    if(parts>MaxParts||parts>in.remaining()/33)throw std::runtime_error("Invalid model cache part count");
    model.collisionParts.reserve(parts);
    for(std::uint32_t i=0;i<parts;++i) {const auto b=in.bounds();const auto first=in.u32(),length=in.u32();model.collisionParts.push_back({b,first,length});}
    if(in.remaining())throw std::runtime_error("Trailing model cache payload");
    validateModel(model,parseMode);
    buildSolidAcceleration(model);
    return model;
}

inline fs::path entryPath(const fs::path& directory,std::span<const std::uint8_t> source,std::uint32_t parseMode) {
    return directory/(digest(source)+"-"+std::to_string(Schema)+"-"+std::to_string(parseMode)+".mwgcmesh");
}
inline std::optional<SolidModel> read(const fs::path& directory,std::span<const std::uint8_t> source,std::uint32_t parseMode,Stats& stats) {
    if(directory.empty()||source.empty()||source.size()>MaxSource)return std::nullopt;
    writeCheckpoint();
    try {
        const auto path=entryPath(directory,source,parseMode);
        std::error_code ec;const auto size=fs::file_size(path,ec);
        if(ec) {++stats.persistentMisses;return std::nullopt;}
        if(size<HeaderSize||size>HeaderSize+MaxSource+MaxPayload)throw std::runtime_error("Invalid model cache file size");
        std::ifstream input(path,std::ios::binary);
        if(!input)throw std::runtime_error("Unreadable model cache");
        std::array<std::uint8_t,HeaderSize> header{};
        if(!input.read(reinterpret_cast<char*>(header.data()),header.size()))throw std::runtime_error("Truncated model cache header");
        Reader h{header};const auto magic=h.take(Magic.size());
        if(!std::equal(magic.begin(),magic.end(),Magic.begin())||h.u32()!=Schema||h.u32()!=parseMode)throw std::runtime_error("Stale model cache schema or parser mode");
        const auto sourceSize=h.u64(),payloadSize=h.u64();
        const auto sourceHash=h.hash(),payloadHash=h.hash();
        if(sourceSize!=source.size()||payloadSize>MaxPayload||size!=HeaderSize+sourceSize+payloadSize||
            !XXH128_isEqual(sourceHash,XXH3_128bits(source.data(),source.size())))throw std::runtime_error("Stale model cache source");
        // Hashes select files, but never substitute for exact source identity.
        std::array<std::uint8_t,65536> chunk{};
        for(std::size_t at=0;at<source.size();) {
            writeCheckpoint();const auto length=std::min(chunk.size(),source.size()-at);
            if(!input.read(reinterpret_cast<char*>(chunk.data()),static_cast<std::streamsize>(length))||
                !std::equal(chunk.begin(),chunk.begin()+static_cast<std::ptrdiff_t>(length),source.begin()+static_cast<std::ptrdiff_t>(at)))throw std::runtime_error("Model cache source bytes differ");
            at+=length;
        }
        std::vector<std::uint8_t> payload(static_cast<std::size_t>(payloadSize));
        for(std::size_t at=0;at<payload.size();) {
            writeCheckpoint();const auto length=std::min<std::size_t>(65536,payload.size()-at);
            if(!input.read(reinterpret_cast<char*>(payload.data()+at),static_cast<std::streamsize>(length)))throw std::runtime_error("Truncated model cache geometry");
            at+=length;
        }
        if(input.peek()!=std::char_traits<char>::eof())throw std::runtime_error("Trailing model cache bytes");
        if(!XXH128_isEqual(payloadHash,XXH3_128bits(payload.data(),payload.size())))throw std::runtime_error("Corrupt model cache payload");
        auto result=deserialize(payload,parseMode);++stats.persistentHits;return result;
    } catch(const std::exception&) {++stats.invalidEntries;++stats.persistentMisses;return std::nullopt;}
}
inline bool write(const fs::path& directory,std::span<const std::uint8_t> source,std::uint32_t parseMode,const SolidModel& model,Stats& stats) {
    if(directory.empty()||source.empty()||source.size()>MaxSource)return false;
    writeCheckpoint();
    try {
        const auto payload=serialize(model,parseMode);
        Writer header;header.bytes.insert(header.bytes.end(),Magic.begin(),Magic.end());header.u32(Schema);header.u32(parseMode);
        header.u64(source.size());header.u64(payload.size());header.hash(source);header.hash(payload);
        fs::create_directories(directory);
        const auto final=entryPath(directory,source,parseMode);
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path staging;
        for(unsigned i=0;i<100;++i) {
            const auto path=directory/(".mwgc-cache-"+std::to_string(stamp)+"-"+std::to_string(i));
            if(fs::create_directory(path)){staging=path;break;}
        }
        if(staging.empty())throw std::runtime_error("Cannot reserve model cache staging directory");
        struct Cleanup {fs::path p;~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}} cleanup{staging};
        const auto temporary=staging/"model.tmp";
        std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
        if(!output)throw std::runtime_error("Cannot create model cache file");
        const auto emit=[&](std::span<const std::uint8_t> bytes) {
            for(std::size_t at=0;at<bytes.size();) {
                writeCheckpoint();const auto length=std::min<std::size_t>(65536,bytes.size()-at);
                output.write(reinterpret_cast<const char*>(bytes.data()+at),static_cast<std::streamsize>(length));
                if(!output)throw std::runtime_error("Cannot write model cache file");
                at+=length;
            }
        };
        emit(header.bytes);emit(source);emit(payload);output.close();
        if(!output)throw std::runtime_error("Cannot finish model cache file");
        writeCheckpoint();
        // Cache publication is independent of output ESP commitment. In
        // particular, never call WriteControl::beginCommit() here: generation
        // must remain cancellable after this small cache file is published.
        fs::rename(temporary,final);
        ++stats.writes;return true;
    } catch(const std::exception&) {++stats.writeFailures;return false;}
}
} // namespace solid_model_cache
