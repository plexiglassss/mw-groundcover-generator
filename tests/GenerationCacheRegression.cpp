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
            GenerationCache c(2*fs::file_size(path));auto key2=key;key2.back()^=1;
            require(c.store(key,payload)&&c.store(key2,payload)&&c.statistics().quotaScans==1,"serial quota accounting avoids repeated directory scans");
            const auto key2Path=dir/(solid_model_cache::digest(key2)+"-1.mwgc-cell");
            const auto unchangedTime=fs::last_write_time(dir);
            fs::remove(key2Path);
            fs::last_write_time(dir,unchangedTime);
            auto key3=key;key3.back()^=2;
            require(c.store(key3,payload)&&c.statistics().quotaScans==2,"external delete frees capacity even when directory timestamp is unchanged");
            require(c.load(key3)==std::optional(payload)&&!fs::exists(key2Path),"reclaimed capacity stores complete replacement checkpoint");
            fs::remove(dir/(solid_model_cache::digest(key3)+"-1.mwgc-cell"));
        }
        const auto good=read(path);
        {
            const auto shared=root/"shared-quota";env("MWGC_CELL_CACHE_DIR",utf8(shared));
            const auto ledger=shared/".mwgc-cell-quota-v1";
            const auto entry=[&](const std::vector<std::uint8_t>& k){return shared/(solid_model_cache::digest(k)+"-1.mwgc-cell");};
            auto key2=key;key2.back()^=1;auto key3=key;key3.back()^=2;
            GenerationCache first(2*good.size()),second(2*good.size());
            require(first.store(key,payload),"first writer initializes shared quota");
            const auto unchangedTime=fs::last_write_time(shared);
            require(second.store(key2,payload),"second writer publishes its checkpoint and shared accounting");
            fs::last_write_time(shared,unchangedTime);
            require(!first.store(key3,payload)&&first.statistics().quotaSkips==1,
                "another writer's addition cannot be hidden by a frozen directory timestamp");
            require(fs::file_size(entry(key))+fs::file_size(entry(key2))==2*good.size()&&!fs::exists(entry(key3)),
                "independent writers do not overcommit the shared checkpoint budget");
            GenerationCache small(good.size()-1);
            require(!small.store(key,payload),"smaller-budget caller rejects oversized shared usage");
            require(!first.store(key3,payload),"small-budget reconciliation cannot understate usage for a larger writer");
            const auto beforeFullScans=first.statistics().quotaScans;
            const auto beforeFullTime=std::chrono::steady_clock::now();
            for(unsigned i=0;i<20;++i)require(!first.store(key3,payload),"full cache continues to refuse new checkpoints");
            const auto elapsed=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-beforeFullTime).count();
            require(first.statistics().quotaScans-beforeFullScans<=1+static_cast<std::size_t>(elapsed/5),
                "repeated full-cache writes use bounded reconciliation rather than scanning for every cell");
            fs::remove(entry(key2));fs::last_write_time(shared,unchangedTime);
            bool reclaimed=false;
            for(unsigned i=0;i<64&&!reclaimed;++i)reclaimed=first.store(key3,payload);
            require(reclaimed&&fs::file_size(entry(key))+fs::file_size(entry(key3))==2*good.size(),
                "deletion from an already-full cache is reclaimed within bounded retries without timestamp change");
            const auto validLedger=read(ledger);
            require(validLedger.size()==32,"quota ledger has bounded fixed-size representation");
            for(unsigned corruption=0;corruption<4;++corruption) {
                auto broken=validLedger;
                if(corruption==0)fs::remove(ledger);
                else {
                    if(corruption==1)broken[8]^=0xff;
                    if(corruption==2)broken.resize(5);
                    if(corruption==3)broken.push_back(0);
                    write(ledger,broken);
                }
                const auto before=first.statistics().quotaScans;
                require(!first.store(key2,payload)&&first.statistics().quotaScans==before+1,
                    "missing, corrupt or partial ledger reconciles actual files before admitting writes");
                require(read(ledger)==validLedger,"reconciliation repairs exact shared usage without losing checkpoints");
            }
            // Simulate a writer that published checkpoint bytes but could not
            // publish its accounting record. Missing ledger must never mean zero.
            fs::remove(ledger);write(entry(key2),good);
            GenerationCache interrupted(2*good.size());
            require(!interrupted.store(key,payload)&&interrupted.statistics().quotaScans==1,
                "interrupted accounting includes every checkpoint already on disk");
            fs::remove(entry(key2));fs::remove(entry(key3));
            GenerationCache repaired(2*good.size());
            fs::create_directory(shared/".mwgc-cell-checkpoint.tmp");
            require(!repaired.store(key2,payload)&&repaired.statistics().writeFailures==1&&!fs::exists(ledger),
                "failed checkpoint publication invalidates previous quota ledger");
            require(repaired.store(key2,payload)&&repaired.statistics().quotaScans==2,
                "write following failure reconciles and rebuilds the ledger");
            require(!repaired.store(key3,payload),"recovered accounting still enforces shared budget");
            fs::remove(entry(key2));
            GenerationCache lateFailure(2*good.size());
            fs::create_directory(shared/".mwgc-cell-quota.tmp");
            require(!lateFailure.store(key3,payload)&&lateFailure.statistics().writeFailures==1,
                "ledger publication failure after checkpoint rename is reported");
            require(lateFailure.load(key3)==std::optional(payload)&&!fs::exists(ledger),
                "checkpoint remains readable after ledger publication failure and accounting stays invalidated");
            require(!fs::exists(root/"shared-quota.mwgc-cell-write-lock"),
                "post-publication accounting failure releases writer lock");
            require(!lateFailure.store(key2,payload)&&lateFailure.statistics().quotaScans==2&&lateFailure.statistics().quotaSkips==1,
                "next write after ledger publication failure reconciles and enforces actual capacity");
            env("MWGC_CELL_CACHE_DIR",utf8(dir));
        }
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
