#include "logic/SolidGeometry.h"
#include "logic/Lawnmower.h"
#include "esp/StaticModelMetadata.h"
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
int checks = 0;
void require(bool value, const char* message) {
    ++checks;
    if (!value) throw std::runtime_error(message);
}
struct Nif {
    std::vector<std::uint8_t> bytes;
    void u16(std::uint16_t x) { for (int i=0;i<2;++i) bytes.push_back(x>>(8*i)); }
    void u32(std::uint32_t x) { for (int i=0;i<4;++i) bytes.push_back(x>>(8*i)); }
    void f(float x) { u32(std::bit_cast<std::uint32_t>(x)); }
    void str(const std::string& x) { u32(static_cast<std::uint32_t>(x.size())); bytes.insert(bytes.end(),x.begin(),x.end()); }
    void v(Vector3 p) { f(p.x);f(p.y);f(p.z); }
    void av(std::uint16_t flags=0) {
        str(""); u32(-1);u32(-1);u16(flags);v({0,0,0});
        for (int i=0;i<9;++i) f(i%4==0?1.0f:0.0f);
        f(1);v({0,0,0});u32(0);u32(0);
    }
    void header(std::uint32_t records) {
        const std::string h="NetImmerse File Format, Version 4.0.0.2\n";
        bytes.insert(bytes.end(),h.begin(),h.end());u32(0x04000002);u32(records);
    }
    void node(const std::string& kind,std::uint32_t child) {
        str(kind);av();u32(1);u32(child);u32(0);
    }
    void shape(std::uint32_t data,std::uint16_t flags=0) {
        str("NiTriShape");av(flags);u32(data);u32(-1);
    }
    void quad(Vector3 a,Vector3 b,Vector3 c,Vector3 d) {
        str("NiTriShapeData");u16(4);u32(1);v(a);v(b);v(c);v(d);u32(0);
        v({0,0,0});f(1000);u32(0);u16(0);u32(0);u16(2);u32(6);
        for (auto index:{0,1,2,0,2,3}) u16(index);
        u16(0);
    }
    void roots() {u32(1);u32(0);}
};
std::vector<std::uint8_t> wallNif(bool explicitCollision,bool hidden=false) {
    Nif n;n.header(3);n.node(explicitCollision?"RootCollisionNode":"NiNode",1);n.shape(2,hidden?1:0);
    n.quad({-300,0,-10},{300,0,-10},{300,0,100},{-300,0,100});n.roots();return n.bytes;
}
std::vector<std::uint8_t> roofNif() {
    Nif n;n.header(3);n.node("NiNode",1);n.shape(2);
    n.quad({-100,-100,100},{100,-100,100},{100,100,100},{-100,100,100});n.roots();return n.bytes;
}
SolidBounds root(float x,float y,float z=0,float radius=10) { return {{x-radius,y-radius,z},{x+radius,y+radius,z+30},true}; }
bool cut(const SolidModel& m,const SolidTransform& t,SolidBounds b,float z,bool building) {
    return intersectsSolidModel(m,t,architecturePlacementBounds(b,transformSolidBounds(m.collisionBounds,t),z,building));
}
}
int main() {
    try {
        using A=ArchitectureClearance;
        require(getLawnmowerRadiusForRefId("ex_drystonewall_end_01")==400,"screenshot wall legacy radius");
        require(getArchitectureClearance("ex_drystonewall_end_01","x/ex_drystonewall_end_01.nif")==A::Surface,"wall classified");
        require(getArchitectureClearance("ex_common_house_01","x/house.nif")==A::Building,"house classified");
        require(getArchitectureClearance("ex_generic_01","architecture/fence_01.nif")==A::Surface,"model basename classifier");
        require(getArchitectureClearance("ex_generic_01","architecture/generic.nif",true)==A::Surface,"real door classified");
        require(getArchitectureClearance("ex_gatehouse_01","x/gatehouse.nif")==A::Building,"gatehouse classified");
        require(getArchitectureClearance("ex_house_wall_01","x/wall.nif")==A::Surface,"house wall not whole building");
        require(getArchitectureClearance("nograss_large_house","x/house.nif")==A::None,"explicit marker retained");
        require(getArchitectureClearance("ex_tree_01","x/tree.nif")==A::None,"trees unchanged");
        require(getArchitectureClearance("terrain_rock_ac_10","x/rock.nif")==A::None,"rocks unchanged");
        require(getArchitectureClearance("flora_bush_01","x/bush.nif")==A::None,"small flora unchanged");
        require(getArchitectureClearance("ex_bridge_01","x/bridge.nif")==A::None,"skip list unchanged");
        require(getArchitectureClearance("ex_generic_01","wall_directory/generic.nif")==A::None,"directory name not classification evidence");
        auto bytes=wallNif(false);
        auto legacy=parseSolidModel(bytes);
        auto visual=parseSolidModel(bytes,true);
        auto explicitModel=parseSolidModel(wallNif(true),true);
        require(!legacy.hasExplicitCollision&&!legacy.usesVisualFallback&&legacy.collisionTriangles.empty(),"old parser semantics");
        require(!visual.hasExplicitCollision&&visual.usesVisualFallback&&visual.collisionTriangles.size()==2,"static visual fallback");
        require(explicitModel.hasExplicitCollision&&!explicitModel.usesVisualFallback&&explicitModel.collisionTriangles.size()==2,"explicit collision preferred");
        auto hidden=parseSolidModel(wallNif(false,true),true);
        require(hidden.collisionTriangles.empty()&&!hidden.usesVisualFallback,"hidden geometry not used as visual fallback");
        auto t=makeSolidTransform({0,0,0},{0,0,0},1);
        require(cut(visual,t,root(0,0),0,false),"wall root collision");
        require(!cut(visual,t,root(0,20),0,false),"grass 20 units away allowed");
        require(!cut(visual,t,root(0,-20),0,false),"opposite side allowed");
        require(cut(visual,t,root(290,0),0,false),"far end blocks roots");
        require(!cut(visual,t,root(320,0),0,false),"beyond end allowed");
        require(!cut(visual,t,root(0,70,0,14),0,false),"patch footprint no legacy 128-unit halo");
        auto rot=makeSolidTransform({8190,0,0},{0,0,1.57079632679f},2);
        require(cut(visual,rot,root(8190,500),0,false),"rotated scaled long wall blocks");
        require(!cut(visual,rot,root(8220,500),0,false),"rotated wall side allowed across cell border");
        auto building=parseSolidModel(roofNif(),true);
        // Roof alone, elevated far above terrain, must not project down to it.
        require(!cut(building,t,root(0,0),0,true),"elevated model does not clear unrelated terrain");
        // A complete house has a vertical span down to the foundation even if
        // its roof is the only horizontal surface above this candidate.
        auto house=building;house.collisionBounds.min.z=-12;
        require(cut(house,t,root(0,0),0,true),"house footprint prevents roots inside");
        require(!cut(house,t,root(120,0),0,true),"outside house footprint allowed");
        require(!cut(house,t,root(0,0),0,false),"open structure uses height rather than roof projection");
        require(!cut(house,t,root(0,0,-80),-80,true),"low ground beneath building allowed");
        require(cut(visual,t,root(0,0,110),110,false),"ground tolerance at top of wall");
        require(!cut(visual,t,root(0,0,130),130,false),"grass high above wall allowed");
        // Separate type indexes keep DOOR overrides/deletions from exposing a
        // stale model path or changing the existing STAT lookup.
        StaticModelMetadataIndex doors,statics;
        StaticModelMetadata door;door.id="door_test";door.model="old.nif";door.valid=true;
        doors.apply(door);require(doors.find("DOOR_TEST")&&*doors.find("door_test")=="old.nif","door case-insensitive lookup");
        door.model="new.nif";doors.apply(door);require(*doors.find("door_test")=="new.nif","door last model wins");
        door.deleted=true;door.valid=false;doors.apply(door);require(!doors.find("door_test"),"door deletion is negative winner");
        door.deleted=false;door.valid=true;doors.apply(door);doors.markNonStatic({"door_test",false,{}});
        require(!doors.find("door_test"),"cross-type ambiguity retained");
        require(!statics.find("door_test"),"door does not leak into static index");
        require(isLawnmowerFootprintStatic("ex_ai_boulder07", "x/rock.nif"), "screenshot rock positively classified");
        require(isLawnmowerFootprintStatic("mod_custom_object01", "x/rock_01.nif"), "renamed rock model basename classified");
        require(isLawnmowerFootprintStatic("ex_statue01", "x/statue01.nif"), "compact statue classified");
        require(!isLawnmowerFootprintStatic("ex_tree_01", "x/rock_01.nif"), "trees retain old policy");
        require(!isLawnmowerFootprintStatic("ex_rock_wall_01", "x/rock_01.nif"), "walls retain architectural policy");
        require(!isLawnmowerFootprintStatic("nograss_small", "x/rock_01.nif"), "explicit marker protected");
        require(!isLawnmowerFootprintStatic("ex_bridge_01", "x/rock_01.nif"), "open bridge unchanged");
        require(!isLawnmowerFootprintStatic("ex_misc01", "rock_directory/generic.nif"), "directory name not enough");
        auto footprint = parseSolidModel(roofNif(), true, true);
        require(footprint.includesVisualSurface && footprint.usesVisualFallback, "rock visual-only parsed");
        auto cutStatic = [](const SolidModel& model, const SolidTransform& tx, SolidBounds b, float terrain, float z) {
            return intersectsSolidModel(model, tx, staticFootprintPlacementBounds(b, transformSolidBounds(model.collisionBounds, tx), terrain, z));
        };
        require(cutStatic(footprint,t,root(0,0),0,0),"elevated rock blocks beneath roof");
        require(!cutStatic(footprint,t,root(130,0),0,0),"outside actual projection allowed");
        require(!cutStatic(footprint,makeSolidTransform({0,0,-200},{0,0,0},1),root(0,0),0,0),"wholly buried rock allowed");
        require(!cutStatic(footprint,t,root(0,0,130),130,130),"surface more than tolerance below terrain allowed");
        require(cutStatic(footprint,t,root(0,0,115),115,115),"near-buried surface protected by tolerance");
        std::cout<<"Architecture clearance regression: "<<checks<<" checks passed\n";return 0;
    } catch(const std::exception& e) { std::cerr<<"Architecture clearance regression failed after "<<checks<<" checks: "<<e.what()<<'\n';return 1; }
}
