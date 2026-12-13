// SPDX-License-Identifier: MIT
#include "logic/SolidAssets.h"
#include "logic/SolidModelCache.h"
#include <bit>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;
namespace cache = solid_model_cache;
namespace {
int checks=0;
void require(bool ok,const char* why) {++checks;if(!ok)throw std::runtime_error(why);}
void env(const char* name,const std::string& value) {
#ifdef _WIN32
    if(_putenv_s(name,value.c_str()))throw std::runtime_error("Cannot set test environment");
#else
    if(setenv(name,value.c_str(),1))throw std::runtime_error("Cannot set test environment");
#endif
}
std::string utf8(const fs::path& path) {const auto p=path.u8string();return {reinterpret_cast<const char*>(p.data()),p.size()};}
struct Cleanup {fs::path root;~Cleanup(){std::error_code ec;fs::remove_all(root,ec);}};
struct Nif {
    std::vector<std::uint8_t> bytes;
    void u16(std::uint16_t x){for(int i=0;i<2;++i)bytes.push_back(static_cast<std::uint8_t>(x>>(8*i)));}
    void u32(std::uint32_t x){for(int i=0;i<4;++i)bytes.push_back(static_cast<std::uint8_t>(x>>(8*i)));}
    void f(float x){u32(std::bit_cast<std::uint32_t>(x));}
    void str(const std::string& x){u32(static_cast<std::uint32_t>(x.size()));bytes.insert(bytes.end(),x.begin(),x.end());}
    void v(Vector3 p){f(p.x);f(p.y);f(p.z);}
    void av(){str("");u32(-1);u32(-1);u16(0);v({0,0,0});for(int i=0;i<9;++i)f(i%4==0?1.f:0.f);f(1);v({0,0,0});u32(0);u32(0);}
    void node(const std::string& type,std::initializer_list<std::uint32_t> children){str(type);av();u32(static_cast<std::uint32_t>(children.size()));for(auto c:children)u32(c);u32(0);}
    void shape(std::uint32_t data){str("NiTriShape");av();u32(data);u32(-1);}
    void quad(float width){str("NiTriShapeData");u16(4);u32(1);v({-width,0,-10});v({width,0,-10});v({width,0,100});v({-width,0,100});u32(0);v({0,0,0});f(1000);u32(0);u16(0);u32(0);u16(2);u32(6);for(auto i:{0,1,2,0,2,3})u16(i);u16(0);}
};
std::vector<std::uint8_t> nif(float width=300, std::uint32_t roots=1) {
    Nif n;const std::string header="NetImmerse File Format, Version 4.0.0.2\n";
    n.bytes.insert(n.bytes.end(),header.begin(),header.end());n.u32(0x04000002);n.u32(6);
    n.node("NiNode",{1,3});n.shape(2);n.quad(width);n.node("RootCollisionNode",{4});n.shape(5);n.quad(width/3);n.u32(roots);for(std::uint32_t i=0;i<roots;++i)n.u32(0);return n.bytes;
}
void writeBytes(const fs::path& path,const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(path.parent_path());std::ofstream out(path,std::ios::binary|std::ios::trunc);out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());out.close();if(!out)throw std::runtime_error("Fixture write failed");
}
std::vector<std::uint8_t> readBytes(const fs::path& path) {std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
void config(const fs::path& path,const std::vector<fs::path>& roots,bool archive=false) {
    std::ofstream out(path);for(const auto& root:roots)out<<"data=\""<<utf8(root)<<"\"\n";if(archive)out<<"fallback-archive=fixture.bsa\n";out.close();if(!out)throw std::runtime_error("Config write failed");
}
void archive(const fs::path& path,const std::vector<std::uint8_t>& source) {
    const std::string name="meshes\\rock.nif";Nif data;data.u32(0x100);data.u32(static_cast<std::uint32_t>(12+name.size()+1));data.u32(1);data.u32(static_cast<std::uint32_t>(source.size()));data.u32(0);data.u32(0);data.bytes.insert(data.bytes.end(),name.begin(),name.end());data.bytes.push_back(0);data.u32(0);data.u32(0);data.bytes.insert(data.bytes.end(),source.begin(),source.end());writeBytes(path,data.bytes);
}
bool same(const SolidModel& a,const SolidModel& b,std::uint32_t mode) {return cache::serialize(a,mode)==cache::serialize(b,mode);}
void rewritePayloadHash(std::vector<std::uint8_t>& bytes) {
    const std::size_t sourceSizeOffset=cache::Magic.size()+8;
    cache::Reader r{std::span<const std::uint8_t>(bytes).subspan(sourceSizeOffset)};
    const auto sourceSize=r.u64(),payloadSize=r.u64();
    const auto start=cache::HeaderSize+sourceSize;
    cache::Writer hash;hash.hash(std::span<const std::uint8_t>(bytes).subspan(start,payloadSize));
    std::copy(hash.bytes.begin(),hash.bytes.end(),bytes.begin()+static_cast<std::ptrdiff_t>(cache::HeaderSize-16));
}
}
int main() {
    try {
        const auto root=fs::temp_directory_path()/("mwgc-asset-cache-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Cleanup cleanup{root};fs::create_directories(root);const auto dir=root/"cache";const auto data=root/"data";const auto cfg=root/"openmw.cfg";
        env("MWGC_MODEL_CACHE_DIR",utf8(dir));env("MWGC_DISABLE_MODEL_CACHE","0");
        const auto source=nif();writeBytes(data/"meshes/rock.nif",source);config(cfg,{data});
        std::shared_ptr<const SolidModel> original;
        std::string fingerprint;
        {
            SolidAssets assets(cfg,nullptr);original=assets.get("rock.nif",true,true);
            require(original&&original->collisionTriangles.size()==4,"cold footprint geometry");
            require(assets.cacheStatistics().parsed==1&&assets.cacheStatistics().writes==1,"cold parse stored");
            require(assets.get("ROCK.NIF",true,true)==original&&assets.cacheStatistics().memoryHits==1,"memory resource alias cache");
            fingerprint=assets.sourceFingerprintFor("rock.nif");require(!fingerprint.empty(),"source signature exposed");
        }
        {
            const auto complexSource=nif(300,20);writeBytes(data/"meshes/complex.nif",complexSource);
            SolidAssets first(cfg,nullptr);const auto a=first.get("complex.nif",true,true);
            SolidAssets second(cfg,nullptr);const auto b=second.get("complex.nif",true,true);
            require(a&&b&&a->collisionTriangles.size()==80&&same(*a,*b,3),"multi-part accelerated model roundtrip");
            require(a->acceleration&&b->acceleration&&second.cacheStatistics().persistentHits==1,"warm cache rebuilds derived BVH");
            const auto tx=makeSolidTransform({40,-90,20},{0.1f,-0.2f,0.7f},1.3f);
            for(int x=-400;x<=400;x+=13) {
                const SolidBounds q{{float(x-10),-90,0},{float(x+10),-70,250},true};
                require(intersectsSolidModel(*a,tx,q)==intersectsSolidModel(*b,tx,q),"warm accelerated collision output exact");
            }
        }
        const auto path=cache::entryPath(dir,source,3);
        require(fs::is_regular_file(path),"persistent cache published");
        {
            SolidAssets assets(cfg,nullptr);const auto warm=assets.get("rock.nif",true,true);
            require(warm&&same(*original,*warm,3),"warm geometry bit preservation");
            require(assets.cacheStatistics().persistentHits==1&&assets.cacheStatistics().parsed==0,"second session parsed cache hit");
            require(assets.sourceFingerprintFor("rock.nif")==fingerprint,"stable source signature");
            const auto tx=makeSolidTransform({40,-90,20},{0.1f,-0.2f,0.7f},1.3f);
            for(int x=-400;x<=400;x+=9) {
                const SolidBounds b{{float(x-10),-90,0},{float(x+10),-70,250},true};
                require(intersectsSolidModel(*original,tx,b)==intersectsSolidModel(*warm,tx,b),"warm collision output exact");
            }
        }
        {
            SolidAssets assets(cfg,nullptr);const auto explicitOnly=assets.get("rock.nif");const auto visual=assets.get("rock.nif",true);const auto unionModel=assets.get("rock.nif",true,true);
            require(explicitOnly&&explicitOnly->collisionTriangles.size()==2&&!explicitOnly->includesVisualSurface,"explicit-only stays separate");
            require(visual==explicitOnly,"supported explicit model memory reuse");
            require(unionModel&&unionModel->collisionTriangles.size()==4&&unionModel->includesVisualSurface,"footprint union remains separate");
        }
        const auto originalTime=fs::last_write_time(data/"meshes/rock.nif");const auto changed=nif(600);require(changed.size()==source.size(),"same-sized replacement fixture");writeBytes(data/"meshes/rock.nif",changed);fs::last_write_time(data/"meshes/rock.nif",originalTime);
        {
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&model->collisionBounds.max.x==600,"same-time replacement invalidates by bytes");
            require(assets.cacheStatistics().persistentHits==0&&assets.cacheStatistics().parsed==1,"changed bytes require parse");
            require(assets.sourceFingerprintFor("rock.nif")!=fingerprint,"changed byte signature");
        }
        const auto overrideRoot=root/"override";writeBytes(overrideRoot/"meshes/rock.nif",source);config(cfg,{data,overrideRoot});
        {
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&model->collisionBounds.max.x==300,"later loose root wins before cache");
            require(assets.cacheStatistics().persistentHits==1,"same exact bytes reusable across providers");
            // Directory enumeration returns native separators on Windows;
            // a literal "meshes/rock.nif" suffix can retain forward slashes.
            // Check file identity, including rejecting the lower-priority file.
            const auto providerText=assets.providerFor("rock.nif");
            const auto provider=fs::path(std::u8string(providerText.begin(),providerText.end()));
            require(fs::equivalent(provider,overrideRoot/"meshes"/"rock.nif"),"provider remains actual winner");
            require(!fs::equivalent(provider,data/"meshes"/"rock.nif"),"provider is not the lower-priority loose file");
        }
        config(cfg,{data});writeBytes(data/"meshes/rock.nif",source);
        const auto good=readBytes(path);
        {
            auto corrupt=good;corrupt.back()^=0x80;writeBytes(path,corrupt);
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&same(*model,*original,3),"payload corruption re-parses real source");
            require(assets.cacheStatistics().invalidEntries==1&&assets.cacheStatistics().parsed==1,"payload checksum failure recorded");
        }
        {
            auto corrupt=good;corrupt[cache::HeaderSize+40]^=1;writeBytes(path,corrupt);
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&same(*model,*original,3)&&assets.cacheStatistics().invalidEntries==1,"source byte comparison rejects wrong content despite matching signature");
        }
        {
            auto corrupt=good;const auto offset=cache::HeaderSize+source.size()+51;
            for(int i=0;i<4;++i)corrupt[offset+i]=0xff;rewritePayloadHash(corrupt);writeBytes(path,corrupt);
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&same(*model,*original,3)&&assets.cacheStatistics().invalidEntries==1,"hostile allocation count is bounded even with valid checksum");
        }
        {
            auto corrupt=good;corrupt.resize(cache::HeaderSize+2);writeBytes(path,corrupt);
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)!=nullptr&&assets.cacheStatistics().invalidEntries==1,"truncated entry reparsed");
        }
        {
            auto corrupt=good;corrupt[cache::Magic.size()]^=0x40;writeBytes(path,corrupt);
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)!=nullptr&&assets.cacheStatistics().invalidEntries==1,"wrong schema invalidates entry");
        }
        env("MWGC_DISABLE_MODEL_CACHE","1");
        {
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)!=nullptr,"disabled disk cache still generates");
            require(assets.cacheDirectory().empty()&&assets.cacheStatistics().persistentHits==0&&assets.cacheStatistics().writes==0&&assets.cacheStatistics().parsed==1,"explicit cache disable honored");
        }
        env("MWGC_DISABLE_MODEL_CACHE","0");const auto blocked=root/"file-in-place-of-cache";writeBytes(blocked,{1,2,3});env("MWGC_MODEL_CACHE_DIR",utf8(blocked));
        {
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)!=nullptr&&assets.cacheStatistics().writeFailures==1,"unwritable cache cannot suppress valid geometry");
        }
        env("MWGC_MODEL_CACHE_DIR",utf8(dir));
        fs::remove(data/"meshes/rock.nif");archive(data/"fixture.bsa",changed);config(cfg,{data},true);
        {
            SolidAssets assets(cfg,nullptr);const auto model=assets.get("rock.nif",true,true);
            require(model&&model->collisionBounds.max.x==600,"archive VFS source chosen");
            require(assets.providerFor("rock.nif").ends_with("fixture.bsa::meshes/rock.nif"),"archive provider recorded");
        }
        const auto bsaTime=fs::last_write_time(data/"fixture.bsa");archive(data/"fixture.bsa",source);fs::last_write_time(data/"fixture.bsa",bsaTime);
        {
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)->collisionBounds.max.x==300,"same-time BSA replacement invalidates by member bytes");
        }
        writeBytes(data/"meshes/rock.nif",changed);
        {
            SolidAssets assets(cfg,nullptr);require(assets.get("rock.nif",true,true)->collisionBounds.max.x==600,"loose asset overrides cached BSA member");
        }
        {
            SolidAssets assets(cfg,nullptr);require(assets.get("missing.nif")==nullptr,"missing model fallback unchanged");
            writeBytes(data/"meshes/new.nif",{1,2,3});SolidAssets malformed(cfg,nullptr);
            require(malformed.get("new.nif")==nullptr&&malformed.cacheStatistics().writes==0,"unsupported model not persistently accepted");
        }
        {
            cache::Stats stats;WriteControl control;control.stop();WriteControlScope scope(control);bool cancelled=false;
            try {cache::write(dir,source,3,*original,stats);}catch(const WriteCancelled&){cancelled=true;}
            require(cancelled&&stats.writes==0,"stop bypasses best-effort cache exception handler");
        }
        {
            cache::Stats stats;WriteControl control;WriteControlScope scope(control);require(cache::write(dir,source,3,*original,stats),"cache publication succeeds");
            require(control.state()==WriteControl::State::Running,"cache publication never commits whole generation");
            control.stop();bool cancelled=false;try{writeCheckpoint();}catch(const WriteCancelled&){cancelled=true;}
            require(cancelled,"stop remains available after cache publication");
        }
        for(const auto& entry:fs::directory_iterator(dir))require(!entry.is_directory(),"no staging directory leaked");
        std::cout<<"Solid asset cache regression: "<<checks<<" checks passed\n";
        return 0;
    } catch(const std::exception& e){std::cerr<<"Solid asset cache regression failed after "<<checks<<" checks: "<<e.what()<<'\n';return 1;}
}
