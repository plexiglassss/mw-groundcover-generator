// SPDX-License-Identifier: MIT
#include "logic/GenerationCache.h"
#include <iostream>
#include <thread>
namespace fs=std::filesystem;
namespace {
int checks=0;
void require(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
void env(const char* name,const std::string& value){
#ifdef _WIN32
    if(_putenv_s(name,value.c_str()))throw std::runtime_error("Cannot set test environment");
#else
    if(setenv(name,value.c_str(),1))throw std::runtime_error("Cannot set test environment");
#endif
}
std::string utf8(const fs::path& path){const auto text=path.u8string();return {reinterpret_cast<const char*>(text.data()),text.size()};}
struct Cleanup{fs::path p;~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}};
std::vector<std::uint8_t> read(const fs::path& p){std::ifstream in(p,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
void write(const fs::path& p,const std::vector<std::uint8_t>& b){std::ofstream out(p,std::ios::binary|std::ios::trunc);out.write(reinterpret_cast<const char*>(b.data()),b.size());out.close();if(!out)throw std::runtime_error("Fixture write failed");}
}
int main(){
    try{
        const auto root=fs::temp_directory_path()/("mwgc-cell-cache-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Cleanup cleanup{root};fs::create_directories(root);const auto dir=root/"cells";
        env("MWGC_CELL_CACHE_DIR",utf8(dir));env("MWGC_DISABLE_CELL_CACHE","0");
        const std::vector<std::uint8_t> key{1,2,0,255,3,4},payload{55,0,66,1,99};
        const auto path=dir/(solid_model_cache::digest(key)+"-1.mwgc-cell");
        {
            GenerationCache c;require(!c.load(key)&&c.statistics().misses==1,"cold cell cache misses");
            require(c.store(key,payload)&&c.statistics().writes==1,"cell checkpoint published");
            const auto p=c.load(key);require(p&&*p==payload&&c.statistics().hits==1,"cell checkpoint byte roundtrip");
        }
        {
            GenerationCache c;auto key2=key;key2.push_back(1);
            require(c.store(key,payload)&&c.store(key2,payload)&&c.statistics().quotaScans==1,"serial quota accounting avoids repeated directory scans");
            const auto key2Path=dir/(solid_model_cache::digest(key2)+"-1.mwgc-cell");
            fs::remove(key2Path);
            require(c.store(key,payload)&&c.statistics().quotaScans==2,"external delete invalidates quota snapshot");
        }
        const auto good=read(path);
        {
            GenerationCache c;const auto p=c.load(key);require(p&&*p==payload,"new process object reuses checkpoint");
            auto changed=key;changed.back()++;require(!c.load(changed),"changed exact dependency key misses");
        }
        {
            GenerationCache c;std::vector<std::uint8_t> empty;
            require(c.store(key,empty),"empty result is cacheable");const auto p=c.load(key);require(p&&p->empty(),"empty payload distinct from miss");
            require(c.store(key,payload),"same key atomic replacement");
        }
        {
            auto broken=good;broken.back()^=1;write(path,broken);GenerationCache c;
            require(!c.load(key)&&c.statistics().invalid==1,"corrupt cell payload rejected");
            require(c.store(key,payload),"corrupt checkpoint repaired without removing destination first");
        }
        {
            auto broken=good;broken[64+2]^=1;write(path,broken);GenerationCache c;
            require(!c.load(key)&&c.statistics().invalid==1,"whole key comparison rejects wrong bytes despite header signature");
        }
        {
            auto broken=good;for(int i=0;i<8;++i)broken[24+i]=255;write(path,broken);GenerationCache c;
            require(!c.load(key)&&c.statistics().invalid==1,"oversized cache payload fails before allocation");
        }
        {
            auto broken=good;broken.resize(20);write(path,broken);GenerationCache c;
            require(!c.load(key)&&c.statistics().invalid==1,"truncated checkpoint rejected");
        }
        {
            auto broken=good;broken[12]=99;write(path,broken);GenerationCache c;
            require(!c.load(key)&&c.statistics().invalid==1,"old schema rejected");
        }
        write(path,good);
        {
            std::vector<std::uint8_t> huge(GenerationCache::MaxKeyBytes+1);GenerationCache c;
            require(!c.load(huge)&&!c.store(huge,payload),"oversized key bypasses disk");
        }
        {
            fs::create_directory(root/"cells.mwgc-cell-write-lock");GenerationCache c;
            require(!c.store(key,payload)&&c.statistics().busySkips==1,"concurrent or interrupted cache writer never blocks generation");
            const auto p=c.load(key);require(p&&*p==payload,"existing checkpoints readable while writer busy");
            fs::remove(root/"cells.mwgc-cell-write-lock");
        }
        {
            const auto filler=dir/(std::string(32,'a')+"-1.mwgc-cell");write(filler,std::vector<std::uint8_t>(1024));
            require(GenerationCache::MaxDiskBytes==2ull*1024ull*1024ull*1024ull,"default hard ceiling is 2 GiB");
            GenerationCache c(1024);require(!c.store(key,payload)&&c.statistics().quotaSkips==1,"cache disk budget skips writes");
            require(fs::is_regular_file(filler)&&read(path)==good,"quota leaves existing files intact");fs::remove(filler);
        }
        {
            const auto unrelated=dir/"unrelated.txt";write(unrelated,{1,2,3});GenerationCache c;
            require(c.store(key,payload)&&read(unrelated)==std::vector<std::uint8_t>({1,2,3}),"unrelated files retained");
        }
        {
            WriteControl control;WriteControlScope scope(control);GenerationCache c;
            require(c.store(key,payload)&&control.state()==WriteControl::State::Running,"checkpoint does not commit output transaction");
            control.stop();bool cancelled=false;try{c.load(key);}catch(const WriteCancelled&){cancelled=true;}
            require(cancelled,"cell cache read honors cancellation");
            cancelled=false;try{c.store(key,payload);}catch(const WriteCancelled&){cancelled=true;}
            require(cancelled,"cell cache write honors cancellation");
        }
        env("MWGC_DISABLE_CELL_CACHE","1");
        {
            GenerationCache c;require(c.directory().empty()&&!c.load(key)&&!c.store(key,payload),"disk cell cache can be disabled");
        }
        env("MWGC_DISABLE_CELL_CACHE","0");const auto blocked=root/"not-a-directory";write(blocked,{1,2,3});env("MWGC_CELL_CACHE_DIR",utf8(blocked));
        {
            GenerationCache c;require(!c.load(key)&&!c.store(key,payload)&&c.statistics().writeFailures==1,"unwritable cache degrades to recomputation");
        }
        require(!fs::exists(root/"cells.mwgc-cell-write-lock"),"no write lock leaked");
        std::cout<<"Generation cache regression: "<<checks<<" checks passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<"Generation cache regression failed after "<<checks<<" checks: "<<e.what()<<'\n';return 1;}
}
