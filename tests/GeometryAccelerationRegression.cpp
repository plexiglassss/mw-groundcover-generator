// SPDX-License-Identifier: MIT
#include "logic/SolidGeometry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
std::size_t comparisons = 0;
void require(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}
void include(SolidBounds& b, Vector3 p) {
    if (!b.valid) { b = {p, p, true}; return; }
    b.min.x = std::min(b.min.x,p.x); b.max.x = std::max(b.max.x,p.x);
    b.min.y = std::min(b.min.y,p.y); b.max.y = std::max(b.max.y,p.y);
    b.min.z = std::min(b.min.z,p.z); b.max.z = std::max(b.max.z,p.z);
}
void addTriangle(SolidModel& model, SolidCollisionPart& part, SolidTriangle triangle) {
    model.collisionTriangles.push_back(triangle);
    for (const auto p : {triangle.a, triangle.b, triangle.c}) {
        include(part.bounds,p); include(model.collisionBounds,p);
    }
    ++part.triangleCount;
}
void addRock(SolidModel& model, unsigned subdivision, Vector3 offset, bool openTop = false) {
    SolidCollisionPart part;
    part.firstTriangle = model.collisionTriangles.size();
    for (unsigned face = 0; face < 6; ++face) {
        if (openTop && face == 5) continue;
        auto vertex = [&](unsigned u, unsigned v) {
            const double a = 2.0*u/subdivision - 1, b = 2.0*v/subdivision - 1;
            double x = a, y = b, z = face%2 ? 1 : -1;
            if (face/2 == 0) { x=z; y=a; z=b; }
            if (face/2 == 1) { y=z; x=a; z=b; }
            const double norm = std::sqrt(x*x+y*y+z*z);
            // A deterministic, smooth irregular surface, with concave regions.
            const double scale = 96 * (1 + .13*std::sin(5*x)*std::cos(4*y)*std::sin(3*z))/norm;
            return Vector3{float(x*scale)+offset.x,float(y*scale)+offset.y,float(z*scale)+offset.z};
        };
        for (unsigned u = 0; u < subdivision; ++u)
            for (unsigned v = 0; v < subdivision; ++v) {
                auto a=vertex(u,v), b=vertex(u+1,v), c=vertex(u+1,v+1), d=vertex(u,v+1);
                addTriangle(model,part,{a,b,c}); addTriangle(model,part,{a,c,d});
            }
    }
    model.collisionParts.push_back(part);
    model.hasExplicitCollision=true;
    model.visualBounds=model.collisionBounds;
}
SolidBounds centered(Vector3 p, Vector3 half) {
    return {{p.x-half.x,p.y-half.y,p.z-half.z},{p.x+half.x,p.y+half.y,p.z+half.z},true};
}
void compare(const SolidModel& model, const PreparedSolidReference& reference, const SolidBounds& bounds) {
    const bool expected=intersectsSolidModelUnaccelerated(model,reference.transform,bounds);
    const bool actual=intersectsSolidModel(model,reference.transform,bounds);
    const bool prepared=intersectsSolidModel(reference,bounds);
    if (expected != actual || expected != prepared) {
        std::cerr << "Mismatch at query " << comparisons << " expected=" << expected << " got=" << actual
                  << " prepared=" << prepared << " min=" << bounds.min.x << ',' << bounds.min.y << ',' << bounds.min.z
                  << " max=" << bounds.max.x << ',' << bounds.max.y << ',' << bounds.max.z << '\n';
        throw std::runtime_error("accelerated/exhaustive mismatch");
    }
    ++comparisons;
}
void differential() {
    std::mt19937 rng(0xC0FFEE);
    std::uniform_real_distribution<float> unit(-1,1), extent(.001f,12), angle(-3.14f,3.14f);
    std::array<SolidModel,4> models;
    addRock(models[0],8,{0,0,0});
    addRock(models[1],8,{0,0,0},true);
    addRock(models[2],6,{-50,0,-10}); addRock(models[2],6,{50,10,30});
    addRock(models[3],4,{0,0,0});
    // Repeated coplanar triangles exercise duplicate-ray-distance handling.
    auto& duplicated=models[3];
    const auto original=duplicated.collisionTriangles;
    for (const auto t : original) addTriangle(duplicated,duplicated.collisionParts[0],t);
    for (auto& model : models) {
        buildSolidAcceleration(model);
        require(bool(model.acceleration),"model acceleration missing");
        for (unsigned t=0;t<24;++t) {
            const float scale=std::array<float,6>{.01f,.5f,1,2,20,100}[t%6];
            const float distance=std::array<float,4>{0,8192,-65536,1000000}[t%4];
            const auto transform=makeSolidTransform({distance,-distance,unit(rng)*400},
                {angle(rng),angle(rng),angle(rng)},scale);
            const auto reference=prepareSolidReference(model,transform);
            for (unsigned i=0;i<256;++i) {
                const auto point=transformSolidPoint({unit(rng)*140,unit(rng)*140,unit(rng)*140},transform);
                const Vector3 half{extent(rng)*scale,extent(rng)*scale,extent(rng)*scale};
                auto bounds=centered(point,half);
                if (i%4==0) bounds=staticFootprintPlacementBounds(bounds,reference.worldCollisionBounds,point.z-2*scale,point.z);
                if (i%7==0) bounds=architecturePlacementBounds(bounds,reference.worldCollisionBounds,point.z,true);
                compare(model,reference,bounds);
            }
            // Surface vertices, neighboring representable floats, and zero-size
            // boxes catch edge contact and precision at remote world positions.
            for (unsigned i=0;i<32;++i) {
                auto point=transformSolidPoint(model.collisionTriangles[(i*17)%model.collisionTriangles.size()].a,transform);
                for (int offset=-1;offset<=1;++offset) {
                    auto p=point;
                    if (offset) p.x=std::nextafter(p.x,offset<0?-std::numeric_limits<float>::infinity():std::numeric_limits<float>::infinity());
                    compare(model,reference,centered(p,{0,0,0}));
                }
            }
        }
    }
    // A raw copy must safely fall back until rebuilt (the stored acceleration
    // was bound to the original vector storage).
    auto copy=models[0];
    compare(copy,prepareSolidReference(copy,SolidTransform{}),centered({0,0,0},{1,1,1}));
    buildSolidAcceleration(copy);
    auto moved=std::move(copy);
    compare(moved,prepareSolidReference(moved,SolidTransform{}),centered({0,0,0},{1,1,1}));
}
void poorlyConditionedAndDegenerate() {
    constexpr std::array<Vector3,3> dirs{{{1,.137f,.251f},{-.227f,1,.413f},{.317f,.193f,1}}};
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> distribution(-128,128);
    for (unsigned d=0;d<3;++d) for (int exponent=-28;exponent<=0;exponent+=2) {
        SolidModel model; model.hasExplicitCollision=true;
        SolidCollisionPart part;
        for (unsigned i=0;i<32;++i) {
            const float delta=std::ldexp(1.f,exponent);
            const Vector3 a{float(i)-16,-64,-64};
            const Vector3 b{a.x+32,a.y+64,a.z-32};
            const Vector3 c{a.x+dirs[d].x*128+delta,a.y+dirs[d].y*128-delta,a.z+dirs[d].z*128+delta};
            addTriangle(model,part,{a,b,c});
        }
        // A truly degenerate triangle remains subject to the same legacy SAT.
        addTriangle(model,part,{{0,0,0},{0,0,0},{0,0,0}});
        addTriangle(model,part,{{-20,-20,-20},{0,0,0},{20,20,20}});
        model.collisionParts.push_back(part);
        buildSolidAcceleration(model);
        for (float scale : {.001f,1.f,10000.f}) {
            const auto reference=prepareSolidReference(model,makeSolidTransform({-8192,8192,0},{.1f,-.4f,.7f},scale));
            for (unsigned i=0;i<64;++i) {
                const auto point=transformSolidPoint({distribution(rng),distribution(rng),distribution(rng)},reference.transform);
                compare(model,reference,centered(point,{.001f*scale,.001f*scale,.001f*scale}));
            }
        }
    }
}
void invalidInput() {
    SolidModel model; addRock(model,4,{0,0,0}); buildSolidAcceleration(model);
    const auto reference=prepareSolidReference(model,SolidTransform{});
    for (auto bounds : {SolidBounds{},SolidBounds{{1,0,0},{0,1,1},true},
                       SolidBounds{{0,0,0},{std::numeric_limits<float>::infinity(),1,1},true}}) {
        bool slow=false,fast=false,prepared=false;
        try { (void)intersectsSolidModelUnaccelerated(model,SolidTransform{},bounds); } catch (const std::runtime_error&) { slow=true; }
        try { (void)intersectsSolidModel(model,SolidTransform{},bounds); } catch (const std::runtime_error&) { fast=true; }
        try { (void)intersectsSolidModel(reference,bounds); } catch (const std::runtime_error&) { prepared=true; }
        require(slow&&fast&&prepared,"invalid query accepted");
    }
    auto invalid=model; invalid.collisionParts[0].triangleCount=model.collisionTriangles.size()+1;
    bool rejected=false;
    try { buildSolidAcceleration(invalid); } catch (const std::runtime_error&) { rejected=true; }
    require(rejected,"invalid part range accepted by acceleration builder");
    invalid=model; invalid.collisionTriangles[0].a.x=std::numeric_limits<float>::quiet_NaN();
    rejected=false;
    try { buildSolidAcceleration(invalid); } catch (const std::runtime_error&) { rejected=true; }
    require(rejected,"nonfinite geometry accepted by acceleration builder");
    rejected=false;
    auto singular=SolidTransform{}; singular.linear.fill(0);
    try { (void)prepareSolidReference(model,singular); } catch (const std::runtime_error&) { rejected=true; }
    require(rejected,"singular prepared transform accepted");
}
void extremeModelCoordinates() {
    std::mt19937 rng(7654);
    std::uniform_real_distribution<float> unit(-1,1);
    for (float magnitude : {1.e-12f,1.e-5f,1.e6f,1.e15f,1.e25f}) {
        SolidModel model; addRock(model,4,{0,0,0});
        model.collisionBounds={}; model.collisionParts[0].bounds={};
        for (auto& triangle : model.collisionTriangles) {
            for (auto* p : {&triangle.a,&triangle.b,&triangle.c}) {
                p->x *= magnitude; p->y *= magnitude; p->z *= magnitude;
                include(model.collisionBounds,*p); include(model.collisionParts[0].bounds,*p);
            }
        }
        buildSolidAcceleration(model);
        const auto reference=prepareSolidReference(model,SolidTransform{});
        for (unsigned i=0;i<512;++i) {
            const Vector3 point{unit(rng)*140*magnitude,unit(rng)*140*magnitude,unit(rng)*140*magnitude};
            compare(model,reference,centered(point,{magnitude,magnitude,magnitude}));
        }
    }
}
void generalAffineTransforms() {
    SolidModel model; addRock(model,8,{0,0,0},true); buildSolidAcceleration(model);
    std::mt19937 rng(5555);
    std::uniform_real_distribution<float> unit(-140,140);
    const std::array<std::array<double,9>,4> matrices{{
        {2,0,0,0,.5,0,0,0,3},
        {-1,0,0,0,1,0,0,0,1},
        {1,.2,.3,0,1.2,.1,.1,0,.9},
        {-.01,.002,0,0,10,.1,0,0,.5}
    }};
    for (const auto& matrix : matrices) {
        SolidTransform transform; transform.linear=matrix; transform.translation={-100000,50000,-50};
        const auto reference=prepareSolidReference(model,transform);
        for (unsigned i=0;i<384;++i) {
            const auto p=transformSolidPoint({unit(rng),unit(rng),unit(rng)},transform);
            compare(model,reference,centered(p,{.01f,.3f,1.f}));
        }
    }
}
void benchmark() {
    SolidModel model; addRock(model,24,{0,0,0},true);
    const auto buildStart=std::chrono::steady_clock::now();
    buildSolidAcceleration(model);
    const double buildSeconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-buildStart).count();
    const auto reference=prepareSolidReference(model,makeSolidTransform({-16384,8192,10},{.1f,.2f,.3f},1.4f));
    std::mt19937 rng(98765);
    std::uniform_real_distribution<float> distribution(-115,115);
    std::vector<SolidBounds> queries;
    for (unsigned i=0;i<6000;++i) {
        const auto point=transformSolidPoint({distribution(rng),distribution(rng),distribution(rng)},reference.transform);
        auto bounds=centered(point,{2,2,2});
        if (i%3==0) bounds=staticFootprintPlacementBounds(bounds,reference.worldCollisionBounds,point.z,point.z);
        queries.push_back(bounds);
    }
    std::array<std::vector<std::uint8_t>,2> results;
    for (auto& result : results) result.resize(queries.size());
    auto run=[&](bool accelerated) {
        const auto start=std::chrono::steady_clock::now();
        std::uint64_t hits=0;
        for (std::size_t i=0;i<queries.size();++i) {
            const bool hit=accelerated ? intersectsSolidModel(reference,queries[i]) : intersectsSolidModelUnaccelerated(model,reference.transform,queries[i]);
            results[accelerated][i]=static_cast<std::uint8_t>(hit);
            hits += hit;
        }
        return std::pair{std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count(),hits};
    };
    const auto slow=run(false),fast=run(true);
    require(results[0]==results[1]&&slow.second==fast.second,"benchmark per-query results differ");
    std::cout << "Benchmark: " << model.collisionTriangles.size() << " triangles, " << queries.size()
              << " queries; exhaustive " << slow.first << " s, accelerated " << fast.first
              << " s, speedup " << slow.first/fast.first << "x; identical hits " << slow.second
              << "; one-time BVH build " << buildSeconds << " s" << '\n';
}
}
int main() {
    try {
        differential(); poorlyConditionedAndDegenerate(); invalidInput(); extremeModelCoordinates(); generalAffineTransforms(); benchmark();
        std::cout << "Geometry acceleration PASS: " << comparisons << " differential queries (legacy, BVH, prepared BVH), invalid-input checks.\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& e) {
        std::cerr << "Geometry acceleration FAIL: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
