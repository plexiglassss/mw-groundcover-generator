// Semantic dependency regression: change one actual parsed setting at a time,
// including fields omitted by the old human-readable configuration logger.
#include "logic/GenerationSnapshot.h"
#include <chrono>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <tuple>

namespace {
using Ini = std::map<std::string, std::map<std::string, std::string>>;
using generation_snapshot::configurationIdentity;
void require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
Ini fixture() {
    return {
        {"global", {{"iZPositionModifier","10"},{"sObjectPrefix","GRS_"},{"bLawnmower","1"},
            {"bLawnmowerDeepClean","1"},{"bLawnmowerPatches","1"},{"fLawnmowerPatchPadding","128"},
            {"bLawnmowerIgnoreOrganicPlants","1"},{"fLawnmowerTreeRadius","120"},{"fLawnmowerTreePatchPadding","100"},
            {"fLawnmowerSmallFloraRadius","30"},{"fLawnmowerSmallFloraPatchPadding","40"},
            {"bLawnmowerScaleDownVegetation","1"},{"bLawnmowerMeshClearance","1"},
            {"fLawnmowerGeneratedFootprint","10"},{"fLawnmowerPatchFootprint","14"},
            {"sLawnmowerOpenMWConfig","config_a.cfg"},{"bLawnmowerArchitectureClearance","1"},
            {"fLawnmowerArchitecturePatchPadding","3"},{"fLawnmowerLegacyObjectPatchPadding","32"},
            {"bLawnmowerStaticFootprint","1"},{"fLawnmowerStaticFootprintPadding","12"}}},
        {"grass:Region", {{"iGap","64"},{"bPlaceGrass","1"},{"bRandClump","1"},{"fSparseTileChance","0.7"},
            {"iZPositionModifier","5"},{"sChance0","60"},{"sMesh0","grass_a.nif"},
            {"sChance1","40"},{"sMesh1","grass_b.nif"},{"bAlignObjectNormalToGround0","1"},
            {"fMinHeight0","-200"},{"fMaxHeight0","300"},{"fPosMin0","-10"},{"fPosMax0","10"},
            {"fSclMin0","0.5"},{"fSclMax0","1.5"},{"fMinimumAngle0","3.25"},{"fMaximumAngle0","80"},
            {"fSolidClearance0","8"},{"sBan0","dirt.dds"},{"iBanOff0","0"},
            {"sBan1","road.dds"},{"iBanOff1","100"},{"bPatch0","1"},{"sPatchName0","flower patch"},
            {"iPatchCellSize0","1024"},{"iPatchGap0","80"},{"fPatchSparseTileChance0","0.8"},
            {"fPatchChance0","0.65"},{"fPatchRadiusMin0","200"},{"fPatchRadiusMax0","400"},
            {"fPatchNoise0","0.5"},{"bPatchSuppressBase0","1"},{"sPatchChance0_0","70"},
            {"sPatchMesh0_0","flower_a.nif"},{"sPatchChance0_1","30"},{"sPatchMesh0_1","flower_b.nif"},
            {"bPatchAlignObjectNormalToGround0_0","1"},{"fPatchMinHeight0_0","-190"},{"fPatchMaxHeight0_0","290"},
            {"fPatchPosMin0_0","-20"},{"fPatchPosMax0_0","20"},{"fPatchSclMin0_0","0.6"},{"fPatchSclMax0_0","1.6"},
            {"fPatchMinimumAngle0_0","4"},{"fPatchMaximumAngle0_0","70"},{"fPatchSolidClearance0_0","6"},
            {"fTextureEdgeFadeDistance","90"},{"fTextureEdgeFadeMinChance","0.4"},{"bBlendNeighborTextures","1"},
            {"fBlendNeighborRadius","150"},{"fBlendNeighborChanceMax","0.8"},
            {"sBlendNeighborAllow0","neighbour_a"},{"sBlendNeighborAllow1","neighbour_b"}}}
    };
}
struct Workspace {
    std::filesystem::path path;
    Workspace() {
        path = std::filesystem::temp_directory_path() / ("mwgc-snapshot-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".ini");
    }
    ~Workspace() { std::error_code error; std::filesystem::remove(path,error); }
    Configuration read(const Ini& data, std::shared_ptr<spdlog::logger> logger) {
        std::ofstream out(path);
        for (const auto& [section, fields] : data) {
            out << '[' << section << "]\n";
            for (const auto& [key,value] : fields) out << key << '=' << value << '\n';
        }
        out.close(); require(bool(out), "Could not write test INI");
        return loadConfigurationFromIni(logger,path);
    }
};
// These optional values cannot all be expressed through the strict INI reader
// (iBanOff is required there), so build the otherwise identical small objects.
Configuration optionalFixture(std::optional<float> z, std::optional<int> offset,
                              std::optional<float> radius, std::optional<float> padding,
                              std::optional<float> legacy) {
    ObjectPlacementPossibility choice{Mesh("grass.nif"),1,true,{-100,100},{0,0},{1,1},Angle::fromDegrees(0),Angle::fromDegrees(90),0};
    PlaceMeshesBehaviour place{false,64,1,z,{choice},{{"dirt",offset}},{},0,0,false,0,0,{}};
    std::map<Selector,Behaviour> values;
    values.emplace(Selector("grass"),Behaviour{place});
    return Configuration(values,0,"GRS_",true,true,true,128,false,120,std::nullopt,radius,padding,false,
                         true,10,14,{},true,0,legacy,true,12);
}
}
int main() {
    try {
        std::vector<spdlog::sink_ptr> sinks;
        auto logger=std::make_shared<spdlog::logger>("snapshot-test",sinks.begin(),sinks.end());
        Workspace workspace;
        auto base=fixture();
        auto cfg=workspace.read(base,logger);
        const auto identity=configurationIdentity(cfg);
        int checks=0;
        auto check=[&](bool passed,const std::string& label){require(passed,label);++checks;};
        check(identity==configurationIdentity(workspace.read(base,logger)),"same parsed config must have same identity");
        const std::vector<std::tuple<std::string,std::string,std::string>> changes{
            {"global","iZPositionModifier","11"},{"global","sObjectPrefix","COV_"},
            {"global","bLawnmower","0"},{"global","bLawnmowerDeepClean","0"},{"global","bLawnmowerPatches","0"},
            {"global","fLawnmowerPatchPadding","129"},{"global","bLawnmowerIgnoreOrganicPlants","0"},
            {"global","fLawnmowerTreeRadius","121"},{"global","fLawnmowerTreePatchPadding","101"},
            {"global","fLawnmowerSmallFloraRadius","31"},{"global","fLawnmowerSmallFloraPatchPadding","41"},
            {"global","bLawnmowerScaleDownVegetation","0"},{"global","bLawnmowerMeshClearance","0"},
            {"global","fLawnmowerGeneratedFootprint","11"},{"global","fLawnmowerPatchFootprint","15"},
            {"global","sLawnmowerOpenMWConfig","config_b.cfg"},{"global","bLawnmowerArchitectureClearance","0"},
            {"global","fLawnmowerArchitecturePatchPadding","4"},{"global","fLawnmowerLegacyObjectPatchPadding","33"},
            {"global","bLawnmowerStaticFootprint","0"},{"global","fLawnmowerStaticFootprintPadding","13"},
            {"grass:Region","bPlaceGrass","0"},{"grass:Region","iGap","65"},{"grass:Region","bRandClump","0"},
            {"grass:Region","fSparseTileChance","0.71"},{"grass:Region","iZPositionModifier","6"},
            {"grass:Region","sChance0","61"},{"grass:Region","sMesh0","new_grass.nif"},
            {"grass:Region","bAlignObjectNormalToGround0","0"},{"grass:Region","fMinHeight0","-201"},
            {"grass:Region","fMaxHeight0","301"},{"grass:Region","fPosMin0","-11"},{"grass:Region","fPosMax0","11"},
            {"grass:Region","fSclMin0","0.6"},{"grass:Region","fSclMax0","1.6"},
            {"grass:Region","fMinimumAngle0","3.5"},{"grass:Region","fMaximumAngle0","81"},
            {"grass:Region","fSolidClearance0","9"},{"grass:Region","sBan0","other.dds"},{"grass:Region","iBanOff0","1"},
            {"grass:Region","bPatch0","0"},{"grass:Region","sPatchName0","other patch"},
            {"grass:Region","iPatchCellSize0","1025"},{"grass:Region","iPatchGap0","81"},
            {"grass:Region","fPatchSparseTileChance0","0.81"},{"grass:Region","fPatchChance0","0.66"},
            {"grass:Region","fPatchRadiusMin0","201"},{"grass:Region","fPatchRadiusMax0","401"},
            {"grass:Region","fPatchNoise0","0.51"},{"grass:Region","bPatchSuppressBase0","0"},
            {"grass:Region","sPatchChance0_0","71"},{"grass:Region","sPatchMesh0_0","new_flower.nif"},
            {"grass:Region","bPatchAlignObjectNormalToGround0_0","0"},{"grass:Region","fPatchMinHeight0_0","-191"},
            {"grass:Region","fPatchMaxHeight0_0","291"},{"grass:Region","fPatchPosMin0_0","-21"},
            {"grass:Region","fPatchPosMax0_0","21"},{"grass:Region","fPatchSclMin0_0","0.7"},
            {"grass:Region","fPatchSclMax0_0","1.7"},{"grass:Region","fPatchMinimumAngle0_0","5"},
            {"grass:Region","fPatchMaximumAngle0_0","71"},{"grass:Region","fPatchSolidClearance0_0","7"},
            {"grass:Region","fTextureEdgeFadeDistance","91"},{"grass:Region","fTextureEdgeFadeMinChance","0.41"},
            {"grass:Region","bBlendNeighborTextures","0"},{"grass:Region","fBlendNeighborRadius","151"},
            {"grass:Region","fBlendNeighborChanceMax","0.81"},{"grass:Region","sBlendNeighborAllow1","replacement"}
        };
        for(const auto& [section,key,value]:changes) {
            auto changed=base;changed[section][key]=value;
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"Unbound setting: "+section+"."+key);
        }
        for(const auto& newName:{"grass2:Region","grass:Region2","grass"}) {
            auto changed=base;auto node=changed.extract("grass:Region");node.key()=newName;changed.insert(std::move(node));
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"Unbound selector change");
        }
        for(const auto& prefix:{"s","sPatch"}) {
            auto changed=base;const std::string suffix=std::string(prefix)=="s"?"0":"0_0";
            const auto value=changed["grass:Region"][std::string(prefix)+"Mesh"+suffix];
            changed["grass:Region"].erase(std::string(prefix)+"Mesh"+suffix);
            changed["grass:Region"][std::string(prefix)+"Id"+suffix]=value;
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"Mesh/ObjectId discriminant omitted");
        }
        {
            auto changed=base;std::swap(changed["grass:Region"]["sMesh0"],changed["grass:Region"]["sMesh1"]);
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"Placement sequence omitted");
        }
        {
            auto changed=base;changed["new_texture"]={{"bPlaceGrass","0"}};
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"Behaviour vector length omitted");
        }
        {
            auto changed=base;std::ostringstream text;text<<std::setprecision(std::numeric_limits<float>::max_digits10)<<std::nextafter(0.5f,1.0f);
            changed["grass:Region"]["fSclMin0"]=text.str();
            check(configurationIdentity(workspace.read(changed,logger))!=identity,"One-ULP float change lost");
        }
        const auto absent=configurationIdentity(optionalFixture({},{},{},{},{}));
        check(configurationIdentity(optionalFixture(0,{},{},{},{}))!=absent,"optional zOffset zero vs absent lost");
        check(configurationIdentity(optionalFixture({},0,{},{},{}))!=absent,"optional ban offset zero vs absent lost");
        check(configurationIdentity(optionalFixture({},{},0,{},{}))!=absent,"optional small-flora radius zero vs absent lost");
        check(configurationIdentity(optionalFixture({},{},{},0,{}))!=absent,"optional small-flora padding zero vs absent lost");
        check(configurationIdentity(optionalFixture({},{},{},{},0))!=absent,"optional legacy padding zero vs absent lost");
        for(unsigned seed:{0u,1u,42u,0xffffffffu})for(unsigned advances:{0u,1u,623u,624u,625u,4096u}) {
            boost::mt19937 original(seed);original.discard(advances);
            auto restored=generation_snapshot::readRng(generation_snapshot::rngText(original));
            check(original==restored,"RNG state round-trip changed state");
            for(int i=0;i<1024;++i)require(original()==restored(),"RNG state round-trip changed future draws");
        }
        const auto validRng=generation_snapshot::rngText(boost::mt19937(42));
        for(const auto& malformed:{std::string{},std::string("not a state"),validRng.substr(0,validRng.size()/2),validRng+" junk"}) {
            bool rejected=false;try{generation_snapshot::readRng(malformed);}catch(const std::exception&){rejected=true;}
            check(rejected,"Malformed RNG state accepted");
        }
        for(const auto& malformed:{generation_snapshot::Bytes{},generation_snapshot::Bytes{255,255,255,255},generation_snapshot::Bytes{4,0,0,0,65}}) {
            bool rejected=false;try{generation_snapshot::Reader reader(malformed);reader.text(32);}catch(const std::exception&){rejected=true;}
            check(rejected,"Truncated/oversized snapshot string accepted");
        }
        std::cout<<"Generation snapshot regression: "<<checks<<" checks passed; all scalar/optional/choice/patch/selector fields, one-ULP identity, and 24 RNG states ×1024 future draws.\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<"Generation snapshot regression failed: "<<error.what()<<'\n';return 1;}
}
