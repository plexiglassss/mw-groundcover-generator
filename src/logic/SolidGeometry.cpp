// SPDX-License-Identifier: MIT
#include "SolidGeometry.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

struct SolidAcceleration {
    struct Node {
        SolidBounds bounds;
        std::uint32_t first = 0;
        std::uint32_t count = 0; // nonzero for a leaf
        std::uint32_t left = 0;
        std::uint32_t right = 0;
    };
    struct Part {
        std::uint32_t root = 0;
        // Near-parallel rays are evaluated without spatial pruning. This keeps
        // the original floating-point intersection decisions even when the
        // determinant is poorly conditioned.
        std::array<std::vector<std::uint32_t>, 3> unprunedRays;
    };
    const SolidTriangle* triangleStorage = nullptr;
    const SolidCollisionPart* partStorage = nullptr;
    std::size_t triangleCount = 0;
    std::size_t partCount = 0;
    std::vector<SolidBounds> triangleBounds;
    std::vector<std::uint8_t> unprunedRayMask;
    std::vector<std::uint32_t> triangleIndices;
    std::vector<Node> nodes;
    std::vector<Part> parts;
};

namespace {
constexpr std::size_t MaxBytes = 64 * 1024 * 1024;
constexpr std::uint32_t MaxRecords = 32768;
constexpr std::size_t MaxVertices = 1000000;
constexpr std::size_t MaxTriangles = 1000000;
constexpr std::size_t MaxWalks = 100000;
constexpr std::size_t MaxDepth = 256;
constexpr double Epsilon = 1e-6;
constexpr std::size_t AccelerationThreshold = 16;
constexpr std::size_t BvhLeafSize = 8;

[[noreturn]] void fail(const std::string& reason) {
    throw std::runtime_error("Solid geometry: " + reason);
}

struct Vec {
    double x = 0, y = 0, z = 0;
    Vec operator+(Vec b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec operator-(Vec b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec operator*(double s) const { return {x * s, y * s, z * s}; }
};
Vec vec(Vector3 p) { return {p.x, p.y, p.z}; }
constexpr std::array<Vec, 3> InteriorDirections{{{1, .137, .251}, {-.227, 1, .413}, {.317, .193, 1}}};
double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
bool finite(Vec p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
bool isBipRoot(std::string_view name) {
    if (name.size() != 5) return false;
    constexpr std::string_view expected = "bip01";
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i] >= 'A' && name[i] <= 'Z' ? name[i] + ('a' - 'A') : name[i];
        if (c != expected[i]) return false;
    }
    return true;
}
Vector3 narrow(Vec p) {
    constexpr double Limit = std::numeric_limits<float>::max() / 16.0;
    if (!finite(p) || std::abs(p.x) > Limit || std::abs(p.y) > Limit || std::abs(p.z) > Limit)
        fail("nonfinite or overflowing coordinate");
    return {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
}

using Matrix = std::array<double, 9>;
Vec apply(const Matrix& m, Vec p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z,
            m[3] * p.x + m[4] * p.y + m[5] * p.z,
            m[6] * p.x + m[7] * p.y + m[8] * p.z};
}
Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            for (int k = 0; k < 3; ++k)
                result[3 * row + col] += a[3 * row + k] * b[3 * k + col];
    return result;
}
void validate(const SolidTransform& t) {
    if (!finite(vec(t.translation))
        || !std::all_of(t.linear.begin(), t.linear.end(), [](double v) { return std::isfinite(v); }))
        fail("invalid affine transform");
}
Matrix inverse(const Matrix& m) {
    const double det = m[0] * (m[4] * m[8] - m[5] * m[7])
                     - m[1] * (m[3] * m[8] - m[5] * m[6])
                     + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (!std::isfinite(det) || std::abs(det) < 1e-18)
        fail("singular affine transform");
    return {(m[4] * m[8] - m[5] * m[7]) / det, (m[2] * m[7] - m[1] * m[8]) / det,
            (m[1] * m[5] - m[2] * m[4]) / det, (m[5] * m[6] - m[3] * m[8]) / det,
            (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
            (m[3] * m[7] - m[4] * m[6]) / det, (m[1] * m[6] - m[0] * m[7]) / det,
            (m[0] * m[4] - m[1] * m[3]) / det};
}
SolidTransform compose(const SolidTransform& parent, const SolidTransform& local) {
    SolidTransform result;
    result.linear = multiply(parent.linear, local.linear);
    result.translation = narrow(apply(parent.linear, vec(local.translation)) + vec(parent.translation));
    validate(result);
    return result;
}
void include(SolidBounds& b, Vector3 p) {
    if (!finite(vec(p))) fail("nonfinite bounds");
    if (!b.valid) { b = {p, p, true}; return; }
    b.min.x = std::min(b.min.x, p.x); b.max.x = std::max(b.max.x, p.x);
    b.min.y = std::min(b.min.y, p.y); b.max.y = std::max(b.max.y, p.y);
    b.min.z = std::min(b.min.z, p.z); b.max.z = std::max(b.max.z, p.z);
}
void validate(const SolidBounds& b) {
    if (!b.valid || !finite(vec(b.min)) || !finite(vec(b.max))
        || b.min.x > b.max.x || b.min.y > b.max.y || b.min.z > b.max.z)
        fail("invalid placement bounds");
}
void roundOutward(SolidBounds& b) {
    if (!b.valid) return;
    const float inf = std::numeric_limits<float>::infinity();
    b.min = {std::nextafter(b.min.x, -inf), std::nextafter(b.min.y, -inf), std::nextafter(b.min.z, -inf)};
    b.max = {std::nextafter(b.max.x, inf), std::nextafter(b.max.y, inf), std::nextafter(b.max.z, inf)};
}
bool contains(const SolidBounds& b, Vec p) {
    return b.valid && p.x >= b.min.x - Epsilon && p.x <= b.max.x + Epsilon
        && p.y >= b.min.y - Epsilon && p.y <= b.max.y + Epsilon
        && p.z >= b.min.z - Epsilon && p.z <= b.max.z + Epsilon;
}

// This reader follows the serialized 4.0.0.2 layouts. It deliberately has no
// record resynchronization: an unfamiliar type stops the model at its boundary.
class Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset = 0;
public:
    std::vector<std::int32_t> links;
    explicit Reader(std::span<const std::uint8_t> input) : bytes(input) {}
    std::size_t remaining() const { return bytes.size() - offset; }
    void need(std::size_t n) const { if (n > remaining()) fail("truncated NIF"); }
    void skip(std::size_t n) { need(n); offset += n; }
    std::uint8_t u8() { need(1); return bytes[offset++]; }
    std::uint16_t u16() {
        need(2); const auto v = static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
        offset += 2; return v;
    }
    std::uint32_t u32() {
        need(4); std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= std::uint32_t(bytes[offset++]) << (8 * i);
        return v;
    }
    float number() {
        const float v = std::bit_cast<float>(u32());
        if (!std::isfinite(v)) fail("nonfinite NIF number");
        return v;
    }
    void numbers(std::size_t count) {
        if (count > remaining() / 4) fail("invalid numeric array length");
        while (count--) number();
    }
    Vector3 vector() { return {number(), number(), number()}; }
    std::uint32_t count(std::uint32_t limit, std::size_t minimumBytes = 0) {
        auto n = u32();
        if (n > limit || (minimumBytes && n > remaining() / minimumBytes)) fail("NIF resource limit");
        return n;
    }
    std::string string(std::uint32_t limit = 1048576) {
        const auto n = count(limit, 1); need(n);
        std::string result(reinterpret_cast<const char*>(bytes.data() + offset), n);
        offset += n; return result;
    }
    std::string line() {
        std::string value;
        while (value.size() < 128) {
            const auto c = u8();
            if (c == '\n') return value;
            value += static_cast<char>(c);
        }
        fail("NIF header too long");
    }
    bool boolean() { return u32() != 0; } // Classic files often encode true as a non-1 integer.
    std::int32_t link() {
        auto v = std::bit_cast<std::int32_t>(u32());
        if (v < -1) fail("invalid negative record link");
        links.push_back(v); return v;
    }
    std::vector<std::int32_t> list() {
        const auto n = count(MaxRecords, 4);
        std::vector<std::int32_t> result; result.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) result.push_back(link());
        return result;
    }
};

struct Record {
    enum Kind { Other, Node, Shape, ShapeData, Alpha } kind = Other;
    std::string type;
    std::string name;
    SolidTransform transform;
    std::int32_t extra = -1, controller = -1, data = -1, skin = -1;
    std::uint16_t flags = 0;
    bool rootCollision = false;
    bool variableTransform = false;
    std::vector<std::int32_t> children;
    std::vector<std::int32_t> properties;
    std::vector<Vector3> vertices;
    std::vector<std::array<std::uint16_t, 3>> triangles;
};

void net(Reader& r, Record& record) {
    record.name = r.string(); record.extra = r.link(); record.controller = r.link();
}
void boundVolume(Reader& r, std::size_t depth = 0) {
    if (depth >= MaxDepth) fail("bounding volume depth limit");
    switch (r.u32()) {
        case 0xffffffffU: return;
        case 0: r.numbers(4); return;
        case 1: r.numbers(15); return;
        case 2: r.numbers(8); return;
        case 3: r.numbers(10); return;
        case 4: {
            const auto n = r.count(1024, 4);
            for (std::uint32_t i = 0; i < n; ++i) boundVolume(r, depth + 1);
            return;
        }
        case 5: r.numbers(4); return;
        default: fail("unsupported bounding volume");
    }
}
void av(Reader& r, Record& record) {
    net(r, record); record.flags = r.u16(); record.transform.translation = r.vector();
    for (auto& value : record.transform.linear) value = r.number();
    const double scale = r.number();
    for (auto& value : record.transform.linear) value *= scale;
    r.numbers(3); record.properties = r.list();
    if (r.boolean()) boundVolume(r);
}

bool isNode(std::string_view t) {
    return t == "NiNode" || t == "RootCollisionNode" || t == "NiBSAnimationNode"
        || t == "NiBSParticleNode" || t == "NiCollisionSwitch" || t == "AvoidNode"
        || t == "NiBillboardNode" || t == "NiSortAdjustNode" || t == "NiSwitchNode"
        || t == "NiLODNode" || t == "NiFltAnimationNode";
}

// Returns whether this was an XYZ rotation group. Every numeric payload is
// consumed and checked even though animation is not evaluated by this reader.
bool keys(Reader& r, std::uint32_t dimensions, bool quaternion = false) {
    const auto n = r.count(100000, 4);
    if (!n) return false;
    const auto interpolation = r.u32();
    if (interpolation == 4 && quaternion) return true;
    std::size_t perKey = 1 + dimensions;
    if (interpolation == 2 && !quaternion) perKey += 2 * dimensions;
    else if (interpolation == 3) perKey += 3;
    else if (interpolation != 1 && interpolation != 2 && interpolation != 5)
        fail("unsupported animation key interpolation");
    r.numbers(std::size_t(n) * perKey);
    return false;
}

void geometry(Reader& r, Record& record, std::size_t& vertexBudget, std::size_t& triangleBudget) {
    const std::uint16_t n = r.u16();
    if (n > MaxVertices - vertexBudget) fail("vertex limit");
    vertexBudget += n;
    if (r.boolean()) {
        r.need(std::size_t(n) * 12); record.vertices.reserve(n);
        for (std::size_t i = 0; i < n; ++i) record.vertices.push_back(r.vector());
    }
    if (r.boolean()) r.numbers(std::size_t(n) * 3);
    r.numbers(4); // Stored bounding sphere; actual vertices determine our bounds.
    if (r.boolean()) r.numbers(std::size_t(n) * 4);
    const auto uvSets = r.u16();
    if (uvSets > 64) fail("UV set limit");
    if (r.boolean()) r.numbers(std::size_t(n) * uvSets * 2);
    const auto triangles = r.u16();
    if (triangles > MaxTriangles - triangleBudget) fail("triangle limit");
    triangleBudget += triangles;
    auto add = [&](std::uint16_t a, std::uint16_t b, std::uint16_t c) {
        if (a >= record.vertices.size() || b >= record.vertices.size() || c >= record.vertices.size())
            fail("triangle vertex index out of range");
        record.triangles.push_back({a, b, c});
    };
    if (record.type == "NiTriShapeData") {
        const auto count = r.u32();
        if (count != std::uint32_t(triangles) * 3) fail("triangle index count mismatch");
        r.need(std::size_t(count) * 2); record.triangles.reserve(triangles);
        for (std::uint32_t i = 0; i < triangles; ++i) {
            const auto a = r.u16(), b = r.u16(), c = r.u16(); add(a, b, c);
        }
        const auto groups = r.u16();
        for (std::uint32_t i = 0; i < groups; ++i) {
            const auto matches = r.u16();
            for (std::uint32_t j = 0; j < matches; ++j)
                if (r.u16() >= n) fail("match group index out of range");
        }
    } else {
        const auto strips = r.u16();
        std::vector<std::uint16_t> lengths; lengths.reserve(strips);
        std::size_t indices = 0;
        for (std::uint32_t i = 0; i < strips; ++i) {
            const auto count = r.u16(); lengths.push_back(count); indices += count;
        }
        if (indices > MaxTriangles * 3) fail("strip index limit");
        r.need(indices * 2);
        for (const auto length : lengths) {
            std::uint16_t a = 0, b = 0;
            for (std::uint32_t j = 0; j < length; ++j) {
                const auto c = r.u16();
                if (c >= record.vertices.size()) fail("strip vertex index out of range");
                if (j >= 2 && a != b && b != c && a != c) {
                    if (record.triangles.size() >= MaxTriangles) fail("strip triangle limit");
                    if (j % 2 == 0) add(a, b, c); else add(a, c, b);
                }
                a = b; b = c;
            }
        }
        // Degenerate strip stitching can make the declared count differ. The
        // expanded count is bounded independently, and all indices are checked.
        if (record.triangles.size() > triangles) {
            const auto extra = record.triangles.size() - triangles;
            if (extra > MaxTriangles - triangleBudget) fail("expanded triangle limit");
            triangleBudget += extra;
        }
    }
}

void parseRecord(Reader& r, Record& rec, std::size_t& vertexBudget, std::size_t& triangleBudget) {
    const auto& t = rec.type;
    if (isNode(t)) {
        rec.kind = Record::Node; rec.rootCollision = t == "RootCollisionNode";
        av(r, rec); rec.children = r.list(); r.list();
        if (t == "NiSwitchNode" || t == "NiLODNode" || t == "NiFltAnimationNode") {
            r.u32(); rec.variableTransform = true;
        }
        if (t == "NiLODNode") { r.numbers(3); const auto n = r.count(MaxRecords, 8); r.numbers(std::size_t(n) * 2); }
        if (t == "NiFltAnimationNode") r.number();
        if (t == "NiSortAdjustNode") { r.u32(); r.link(); }
        if (t == "NiBillboardNode" || t == "NiCollisionSwitch") rec.variableTransform = true;
    } else if (t == "NiTriShape" || t == "NiTriStrips") {
        rec.kind = Record::Shape; av(r, rec); rec.data = r.link(); rec.skin = r.link();
    } else if (t == "NiTriShapeData" || t == "NiTriStripsData") {
        rec.kind = Record::ShapeData; geometry(r, rec, vertexBudget, triangleBudget);
    } else if (t == "NiTexturingProperty") {
        net(r, rec); r.u16(); r.u32(); const auto n = r.count(32, 4);
        for (std::uint32_t i = 0; i < n; ++i) {
            if (!r.boolean()) continue;
            r.link(); r.u32(); r.u32(); r.u32(); r.skip(6);
            if (i == 5) r.numbers(6);
        }
    } else if (t == "NiSourceTexture") {
        net(r, rec); const auto external = r.u8();
        if (external) r.string(); else if (r.u8()) r.link();
        r.u32(); r.u32(); r.u32(); r.u8();
    } else if (t == "NiMaterialProperty") {
        net(r, rec); r.u16(); r.numbers(14);
    } else if (t == "NiAlphaProperty") {
        rec.kind = Record::Alpha; net(r, rec); r.u16(); r.u8();
    } else if (t == "NiShadeProperty" || t == "NiSpecularProperty" || t == "NiDitherProperty"
            || t == "NiWireframeProperty" || t == "NiZBufferProperty") {
        net(r, rec); r.u16();
    } else if (t == "NiVertexColorProperty") {
        net(r, rec); r.u16(); r.u32(); r.u32();
    } else if (t == "NiFogProperty") {
        net(r, rec); r.u16(); r.numbers(4);
    } else if (t == "NiStencilProperty") {
        net(r, rec); r.u16(); r.u8(); r.skip(7 * 4);
    } else if (t == "NiKeyframeController" || t == "NiVisController" || t == "NiAlphaController"
            || t == "NiMaterialColorController" || t == "NiUVController") {
        r.link(); r.u16(); r.numbers(4); r.link();
        if (t == "NiUVController") r.u16();
        r.link();
    } else if (t == "NiKeyframeData") {
        if (keys(r, 4, true)) { r.u32(); keys(r, 1); keys(r, 1); keys(r, 1); }
        keys(r, 3); keys(r, 1);
    } else if (t == "NiPosData" || t == "NiFloatData" || t == "NiColorData") {
        keys(r, t == "NiPosData" ? 3 : (t == "NiColorData" ? 4 : 1));
    } else if (t == "NiUVData") {
        for (int i = 0; i < 4; ++i) keys(r, 1);
    } else if (t == "NiVisData") {
        const auto n = r.count(100000, 5);
        for (std::uint32_t i = 0; i < n; ++i) { r.number(); r.u8(); }
    } else if (t == "NiStringExtraData" || t == "NiExtraData" || t == "NiBinaryExtraData"
            || t == "NiTextKeyExtraData" || t == "NiStringsExtraData" || t == "NiFloatExtraData"
            || t == "NiIntegerExtraData" || t == "NiBooleanExtraData" || t == "NiVectorExtraData") {
        rec.extra = r.link(); const auto bytes = r.u32();
        if (t == "NiStringExtraData") rec.name = r.string();
        else if (t == "NiExtraData") r.skip(bytes);
        else if (t == "NiBinaryExtraData") r.skip(r.count(MaxBytes, 1));
        else if (t == "NiFloatExtraData") r.number();
        else if (t == "NiIntegerExtraData" || t == "NiBooleanExtraData") r.u32();
        else if (t == "NiVectorExtraData") r.numbers(4);
        else {
            const auto n = r.count(100000, t == "NiTextKeyExtraData" ? 8 : 4);
            for (std::uint32_t i = 0; i < n; ++i) {
                if (t == "NiTextKeyExtraData") r.number();
                r.string();
            }
        }
    } else if (t == "NiSequenceStreamHelper") {
        net(r, rec);
    } else {
        fail("unsupported NIF record " + t);
    }
}

bool separated(Vec axis, const std::array<Vec, 3>& triangle, Vec half) {
    const double length2 = dot(axis, axis);
    if (length2 < 1e-24) return false;
    const double a = dot(axis, triangle[0]), b = dot(axis, triangle[1]), c = dot(axis, triangle[2]);
    const double radius = std::abs(axis.x) * half.x + std::abs(axis.y) * half.y + std::abs(axis.z) * half.z;
    const double tolerance = Epsilon * std::sqrt(length2);
    return std::min({a, b, c}) > radius + tolerance || std::max({a, b, c}) < -radius - tolerance;
}
bool triangleBox(const std::array<Vec, 3>& triangle, Vec half) {
    const std::array<Vec, 3> boxAxes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    for (const auto axis : boxAxes) if (separated(axis, triangle, half)) return false;
    const std::array<Vec, 3> edges{{triangle[1] - triangle[0], triangle[2] - triangle[1], triangle[0] - triangle[2]}};
    if (separated(cross(edges[0], edges[1]), triangle, half)) return false;
    for (const auto edge : edges)
        for (const auto axis : boxAxes)
            if (separated(cross(edge, axis), triangle, half)) return false;
    return true;
}

// Ray candidates are deliberately broader than the exact Moller-Trumbore
// test below. The barycentric test admits points just outside an edge. Padding
// also covers rounding in ray/triangle arithmetic for well-conditioned rays;
// near-parallel triangles are separately visited without BVH pruning.
bool rayTouchesBounds(const SolidBounds& bounds, Vec origin, Vec direction) {
    const std::array<double, 3> lo{bounds.min.x, bounds.min.y, bounds.min.z};
    const std::array<double, 3> hi{bounds.max.x, bounds.max.y, bounds.max.z};
    const std::array<double, 3> p{origin.x, origin.y, origin.z};
    const std::array<double, 3> d{direction.x, direction.y, direction.z};
    double coordinateScale = 1;
    for (std::size_t axis = 0; axis < 3; ++axis)
        coordinateScale = std::max({coordinateScale, std::abs(lo[axis]), std::abs(hi[axis]), std::abs(p[axis])});
    // Include all origin coordinates: a ray from another distant part of a
    // long shape can suffer cancellation even beside a tiny triangle at zero.
    const double padding = 8 * Epsilon * coordinateScale;
    double near = Epsilon;
    double far = std::numeric_limits<double>::infinity();
    for (std::size_t axis = 0; axis < 3; ++axis) {
        double a = (lo[axis] - padding - p[axis]) / d[axis];
        double b = (hi[axis] + padding - p[axis]) / d[axis];
        if (a > b) std::swap(a, b);
        near = std::max(near, a);
        far = std::min(far, b);
        if (near > far) return false;
    }
    return true;
}

template<class BoundsPredicate, class TriangleVisitor>
bool visitBvh(const SolidAcceleration& acceleration, std::uint32_t root,
              BoundsPredicate&& overlaps, TriangleVisitor&& visit) {
    if (root == std::numeric_limits<std::uint32_t>::max()) return false;
    // Median splits and the bounded triangle count limit tree depth to twenty.
    std::array<std::uint32_t, 64> pending{};
    std::size_t count = 1;
    pending[0] = root;
    while (count) {
        const auto& node = acceleration.nodes[pending[--count]];
        if (!overlaps(node.bounds)) continue;
        if (node.count) {
            for (std::size_t i = node.first; i < std::size_t(node.first) + node.count; ++i)
                if (visit(acceleration.triangleIndices[i])) return true;
        } else {
            pending[count++] = node.right;
            pending[count++] = node.left;
        }
    }
    return false;
}

const SolidAcceleration* accelerationFor(const SolidModel& model) {
    const auto* acceleration = model.acceleration.get();
    // A copy or reallocation may no longer use the source geometry. Such models
    // safely use exhaustive queries until their owner explicitly rebuilds.
    if (!acceleration || acceleration->triangleStorage != model.collisionTriangles.data()
        || acceleration->partStorage != model.collisionParts.data()
        || acceleration->triangleCount != model.collisionTriangles.size()
        || acceleration->partCount != model.collisionParts.size()) return nullptr;
    return acceleration;
}

bool interior(const SolidModel& model, const SolidCollisionPart& part, Vec point,
              const SolidAcceleration* acceleration, std::size_t partIndex) {
    if (!contains(part.bounds, point)) return false;
    // Collision shells in the actual vanilla and Remiros assets can omit caps.
    // A majority of three non-axis rays is a conservative interior estimate,
    // restricted to this individual shape's bounds rather than a union box.
    unsigned votes = 0;
    std::vector<double> hits;
    hits.reserve(acceleration ? std::min<std::size_t>(part.triangleCount, 64) : part.triangleCount);
    for (std::size_t directionIndex = 0; directionIndex < InteriorDirections.size(); ++directionIndex) {
        const auto direction = InteriorDirections[directionIndex];
        hits.clear();
        const auto testTriangle = [&](std::size_t i) {
            const auto& triangle = model.collisionTriangles[i];
            const Vec a = vec(triangle.a), e1 = vec(triangle.b) - a, e2 = vec(triangle.c) - a;
            const Vec p = cross(direction, e2);
            const double determinant = dot(e1, p);
            if (std::abs(determinant) < 1e-12) return;
            const Vec s = point - a, q = cross(s, e1);
            const double u = dot(s, p) / determinant, v = dot(direction, q) / determinant;
            if (u < -1e-9 || v < -1e-9 || u + v > 1 + 1e-9) return;
            const double distance = dot(e2, q) / determinant;
            if (distance > Epsilon) hits.push_back(distance);
        };
        if (acceleration) {
            const auto& tree = acceleration->parts[partIndex];
            for (const auto i : tree.unprunedRays[directionIndex]) testTriangle(i);
            visitBvh(*acceleration, tree.root,
                [&](const SolidBounds& bounds) { return rayTouchesBounds(bounds, point, direction); },
                [&](std::size_t i) {
                    if (!(acceleration->unprunedRayMask[i] & (1 << directionIndex))) testTriangle(i);
                    return false;
                });
        } else {
            for (std::size_t i = part.firstTriangle; i < part.firstTriangle + part.triangleCount; ++i)
                testTriangle(i);
        }
        std::sort(hits.begin(), hits.end());
        std::size_t crossings = 0;
        double last = -std::numeric_limits<double>::infinity();
        for (double distance : hits) {
            if (distance - last > Epsilon * std::max(1.0, std::abs(distance))) { ++crossings; last = distance; }
        }
        if (crossings % 2) ++votes;
    }
    return votes >= 2;
}

} // namespace

void buildSolidAcceleration(SolidModel& model) {
    model.acceleration.reset();
    if (model.collisionTriangles.size() < AccelerationThreshold || model.collisionParts.empty()) return;
    if (model.collisionTriangles.size() > MaxTriangles) fail("acceleration triangle limit");
    std::size_t totalIndices = 0;
    for (const auto& part : model.collisionParts) {
        validate(part.bounds);
        if (part.firstTriangle > model.collisionTriangles.size()
            || part.triangleCount > model.collisionTriangles.size() - part.firstTriangle)
            fail("invalid collision part range");
        // Parsed parts never overlap. Hand-constructed models may do so; their
        // exhaustive path remains available without unbounded derived storage.
        if (part.triangleCount > MaxTriangles - totalIndices) return;
        totalIndices += part.triangleCount;
    }
    auto acceleration = std::make_shared<SolidAcceleration>();
    acceleration->triangleStorage = model.collisionTriangles.data();
    acceleration->partStorage = model.collisionParts.data();
    acceleration->triangleCount = model.collisionTriangles.size();
    acceleration->partCount = model.collisionParts.size();
    acceleration->triangleBounds.reserve(model.collisionTriangles.size());
    acceleration->unprunedRayMask.reserve(model.collisionTriangles.size());
    for (const auto& t : model.collisionTriangles) {
        SolidBounds bounds;
        include(bounds, t.a); include(bounds, t.b); include(bounds, t.c);
        acceleration->triangleBounds.push_back(bounds);
        const Vec e1 = vec(t.b) - vec(t.a), e2 = vec(t.c) - vec(t.a);
        const double edgeScale = std::sqrt(dot(e1, e1) * dot(e2, e2));
        std::uint8_t mask = 0;
        for (std::size_t i = 0; i < InteriorDirections.size(); ++i) {
            const auto direction = InteriorDirections[i];
            const double determinant = dot(e1, cross(direction, e2));
            if (std::abs(determinant) >= 1e-12
                && std::abs(determinant) <= 1e-7 * edgeScale * std::sqrt(dot(direction, direction)))
                mask |= static_cast<std::uint8_t>(1 << i);
        }
        acceleration->unprunedRayMask.push_back(mask);
    }
    acceleration->triangleIndices.reserve(totalIndices);
    acceleration->nodes.reserve(totalIndices / 2 + model.collisionParts.size());
    acceleration->parts.reserve(model.collisionParts.size());
    std::function<std::uint32_t(std::size_t, std::size_t)> build;
    build = [&](std::size_t first, std::size_t count) -> std::uint32_t {
        const auto index = static_cast<std::uint32_t>(acceleration->nodes.size());
        acceleration->nodes.emplace_back();
        SolidBounds bounds;
        for (std::size_t i = first; i < first + count; ++i) {
            const auto& triangleBounds = acceleration->triangleBounds[acceleration->triangleIndices[i]];
            include(bounds, triangleBounds.min); include(bounds, triangleBounds.max);
        }
        acceleration->nodes[index].bounds = bounds;
        if (count <= BvhLeafSize) {
            acceleration->nodes[index].first = static_cast<std::uint32_t>(first);
            acceleration->nodes[index].count = static_cast<std::uint32_t>(count);
            return index;
        }
        const std::array<double, 3> extents{double(bounds.max.x) - bounds.min.x,
            double(bounds.max.y) - bounds.min.y, double(bounds.max.z) - bounds.min.z};
        const auto axis = static_cast<std::size_t>(std::max_element(extents.begin(), extents.end()) - extents.begin());
        const auto centerAtAxis = [&](std::uint32_t triangle) {
            const auto& b = acceleration->triangleBounds[triangle];
            if (axis == 0) return double(b.min.x) + b.max.x;
            if (axis == 1) return double(b.min.y) + b.max.y;
            return double(b.min.z) + b.max.z;
        };
        const auto half = count / 2;
        auto begin = acceleration->triangleIndices.begin();
        std::nth_element(begin + first, begin + first + half, begin + first + count,
            [&](std::uint32_t a, std::uint32_t b) {
                const double ca = centerAtAxis(a), cb = centerAtAxis(b);
                return ca == cb ? a < b : ca < cb;
            });
        const auto left = build(first, half);
        const auto right = build(first + half, count - half);
        acceleration->nodes[index].left = left;
        acceleration->nodes[index].right = right;
        return index;
    };
    for (const auto& part : model.collisionParts) {
        SolidAcceleration::Part tree;
        tree.root = std::numeric_limits<std::uint32_t>::max();
        const auto first = acceleration->triangleIndices.size();
        for (std::size_t i = part.firstTriangle; i < part.firstTriangle + part.triangleCount; ++i) {
            acceleration->triangleIndices.push_back(static_cast<std::uint32_t>(i));
            for (std::size_t direction = 0; direction < InteriorDirections.size(); ++direction)
                if (acceleration->unprunedRayMask[i] & (1 << direction))
                    tree.unprunedRays[direction].push_back(static_cast<std::uint32_t>(i));
        }
        if (part.triangleCount) tree.root = build(first, part.triangleCount);
        acceleration->parts.push_back(std::move(tree));
    }
    model.acceleration = std::move(acceleration);
}

SolidModel parseSolidModel(std::span<const std::uint8_t> bytes, bool allowVisualFallback, bool includeVisualWithCollision) {
    if (bytes.empty() || bytes.size() > MaxBytes) fail("NIF byte size limit");
    Reader reader(bytes);
    if (reader.line() != "NetImmerse File Format, Version 4.0.0.2" || reader.u32() != 0x04000002)
        fail("unsupported NIF version (requires NetImmerse4.0.0.2)");
    const auto count = reader.count(MaxRecords, 4);
    if (!count) fail("NIF has no records");
    std::vector<Record> records; records.reserve(count);
    std::size_t vertexBudget = 0, triangleBudget = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& record = records.emplace_back(); record.type = reader.string(128);
        parseRecord(reader, record, vertexBudget, triangleBudget);
        // Classic static root-node transforms are ignored by OpenMW. This
        // exception is part of interpreting the asset, not a reference transform.
        if (i == 0 && record.kind == Record::Node && !isBipRoot(record.name))
            record.transform = SolidTransform{};
    }
    const auto roots = reader.list();
    if (roots.empty() || std::none_of(roots.begin(), roots.end(), [](auto i) { return i >= 0; }))
        fail("NIF has no roots");
    if (reader.remaining()) fail("trailing bytes after NIF root table");
    for (const auto link : reader.links)
        if (link >= static_cast<std::int32_t>(count)) fail("record link out of range");

    // Validate all node subgraphs, including orphaned data. A referenced graph
    // cycle cannot be accepted merely because that branch is currently hidden.
    std::vector<std::uint8_t> colour(count, 0);
    std::function<void(std::int32_t, std::size_t)> check = [&](std::int32_t index, std::size_t depth) {
        if (index < 0) return;
        if (depth >= MaxDepth) fail("node graph depth limit");
        if (colour[index] == 1) fail("cyclic node graph");
        if (colour[index] == 2) return;
        colour[index] = 1;
        const auto& record = records[index];
        for (const auto child : record.children) {
            if (child >= 0 && records[child].kind != Record::Node && records[child].kind != Record::Shape)
                fail("node child has an incompatible record type");
            check(child, depth + 1);
        }
        colour[index] = 2;
    };
    for (std::uint32_t i = 0; i < count; ++i) check(static_cast<std::int32_t>(i), 0);

    SolidModel model;
    SolidModel visualFallback;
    bool collectFallback = false;
    std::size_t walks = 0;
    std::function<void(std::int32_t, const SolidTransform&, bool, bool, bool, std::size_t)> walk;
    walk = [&](std::int32_t index, const SolidTransform& parent, bool collision, bool animated,
               bool hidden, std::size_t depth) {
        if (index < 0) return;
        if (++walks > MaxWalks || depth >= MaxDepth) fail("node traversal limit");
        const auto& record = records[index];
        if (record.kind != Record::Node && record.kind != Record::Shape) fail("non-spatial root or child");
        const auto transform = compose(parent, record.transform);
        animated = animated || record.controller >= 0 || record.variableTransform;
        hidden = hidden || (record.flags & 1) != 0;
        collision = collision || record.rootCollision;
        if (record.rootCollision) model.hasExplicitCollision = true;
        if (record.kind == Record::Shape) {
            if (record.data < 0 || records[record.data].kind != Record::ShapeData)
                fail("shape has no valid geometry data");
            const auto& data = records[record.data];
            if ((record.type == "NiTriShape") != (data.type == "NiTriShapeData"))
                fail("shape and geometry data type mismatch");
            if (collision && (animated || record.skin >= 0)) fail("animated or skinned collision is unsupported");
            if (!collision && (animated || record.skin >= 0)) model.visualBoundsReliable = false;
            if (collision || !hidden) {
                std::vector<Vector3> transformed; transformed.reserve(data.vertices.size());
                for (const auto vertex : data.vertices) {
                    const auto p = transformSolidPoint(vertex, transform); transformed.push_back(p);
                    if (!collision) include(model.visualBounds, p);
                }
                if ((!collectFallback && collision) || (collectFallback && !collision && !animated && record.skin < 0)) {
                    auto& target = collision ? model : visualFallback;
                    SolidCollisionPart part; part.firstTriangle = target.collisionTriangles.size();
                    for (const auto& triangle : data.triangles) {
                        if (target.collisionTriangles.size() >= MaxTriangles) fail("instanced triangle limit");
                        const SolidTriangle t{transformed[triangle[0]], transformed[triangle[1]], transformed[triangle[2]]};
                        // Degenerate stitching triangles have no solid surface.
                        if (dot(cross(vec(t.b) - vec(t.a), vec(t.c) - vec(t.a)),
                                cross(vec(t.b) - vec(t.a), vec(t.c) - vec(t.a))) < 1e-20) continue;
                        target.collisionTriangles.push_back(t);
                        for (const auto p : {t.a, t.b, t.c}) { include(part.bounds, p); include(target.collisionBounds, p); }
                    }
                    part.triangleCount = target.collisionTriangles.size() - part.firstTriangle;
                    if (part.triangleCount) target.collisionParts.push_back(part);
                }
            }
        }
        for (const auto child : record.children) walk(child, transform, collision, animated, hidden, depth + 1);
    };
    for (const auto root : roots) walk(root, SolidTransform{}, false, false, false, 0);
    if ((includeVisualWithCollision || (allowVisualFallback && model.collisionTriangles.empty())) && model.visualBoundsReliable) {
        // Existing callers still prefer explicit collision. Footprint statics
        // additionally need the real visible surface to cover under-modeled collision.
        collectFallback = true;
        walks = 0;
        for (const auto root : roots) walk(root, SolidTransform{}, false, false, false, 0);
    }
    if (!visualFallback.collisionTriangles.empty() && visualFallback.collisionBounds.valid) {
        model.includesVisualSurface = true;
        if (model.collisionTriangles.empty()) {
            model.collisionTriangles = std::move(visualFallback.collisionTriangles);
            model.collisionParts = std::move(visualFallback.collisionParts);
            model.collisionBounds = visualFallback.collisionBounds;
            model.hasExplicitCollision = false;
            model.usesVisualFallback = true;
        } else {
            const auto offset = model.collisionTriangles.size();
            if (visualFallback.collisionTriangles.size() > MaxTriangles - offset) fail("combined footprint triangle limit");
            model.collisionTriangles.insert(model.collisionTriangles.end(), visualFallback.collisionTriangles.begin(), visualFallback.collisionTriangles.end());
            for (auto part : visualFallback.collisionParts) {
                part.firstTriangle += offset;
                model.collisionParts.push_back(part);
            }
            include(model.collisionBounds, visualFallback.collisionBounds.min);
            include(model.collisionBounds, visualFallback.collisionBounds.max);
        }
    }
    buildSolidAcceleration(model);
    return model;
}

SolidTransform makeSolidTransform(Vector3 position, Vector3 rotation, float scale) {
    if (!finite(vec(position)) || !finite(vec(rotation)) || !std::isfinite(scale) || scale <= 0)
        fail("invalid position, rotation, or scale");
    const double cx = std::cos(-rotation.x), sx = std::sin(-rotation.x);
    const double cy = std::cos(-rotation.y), sy = std::sin(-rotation.y);
    const double cz = std::cos(-rotation.z), sz = std::sin(-rotation.z);
    const Matrix x{1, 0, 0, 0, cx, -sx, 0, sx, cx};
    const Matrix y{cy, 0, sy, 0, 1, 0, -sy, 0, cy};
    const Matrix z{cz, -sz, 0, sz, cz, 0, 0, 0, 1};
    SolidTransform t; t.linear = multiply(multiply(x, y), z); t.translation = position;
    for (auto& value : t.linear) value *= scale;
    validate(t); return t;
}

Vector3 transformSolidPoint(Vector3 point, const SolidTransform& transform) {
    validate(transform);
    return narrow(apply(transform.linear, vec(point)) + vec(transform.translation));
}

SolidBounds transformSolidBounds(const SolidBounds& bounds, const SolidTransform& transform) {
    if (!bounds.valid) return {};
    validate(bounds); validate(transform);
    SolidBounds result;
    for (unsigned i = 0; i < 8; ++i) {
        const Vector3 p{i & 1 ? bounds.max.x : bounds.min.x, i & 2 ? bounds.max.y : bounds.min.y,
                        i & 4 ? bounds.max.z : bounds.min.z};
        include(result, transformSolidPoint(p, transform));
    }
    // Round outward at the public float boundary, including far world positions.
    roundOutward(result);
    return result;
}

bool solidBoundsOverlap(const SolidBounds& a, const SolidBounds& b) {
    if (!a.valid || !b.valid) return false;
    validate(a); validate(b);
    return double(a.min.x) <= b.max.x + Epsilon && double(a.max.x) >= b.min.x - Epsilon
        && double(a.min.y) <= b.max.y + Epsilon && double(a.max.y) >= b.min.y - Epsilon
        && double(a.min.z) <= b.max.z + Epsilon && double(a.max.z) >= b.min.z - Epsilon;
}

SolidBounds architecturePlacementBounds(SolidBounds placement, const SolidBounds& obstacle,
    float groundZ, bool building) {
    constexpr float groundTolerance = 24.0f;
    // Include the root even if the visible plant mesh starts above it.
    placement.min.z = std::min(placement.min.z, groundZ - groundTolerance);
    placement.max.z = std::max(placement.max.z, groundZ);
    if (building && groundZ >= obstacle.min.z - groundTolerance && groundZ <= obstacle.max.z)
        placement.max.z = std::max(placement.max.z, obstacle.max.z);
    return placement;
}

SolidBounds staticFootprintPlacementBounds(SolidBounds placement, const SolidBounds& obstacle,
    float terrainZ, float rootZ) {
    constexpr float groundTolerance = 24.0f;
    placement.min.z = std::min({placement.min.z, terrainZ - groundTolerance, rootZ});
    placement.max.z = std::max({placement.max.z, terrainZ, rootZ, obstacle.max.z});
    return placement;
}

namespace {
void validateSolidModel(const SolidModel& model) {
    if ((!model.hasExplicitCollision && !model.usesVisualFallback) || model.collisionTriangles.empty() || model.collisionParts.empty())
        fail("usable solid geometry is unavailable");
    validate(model.collisionBounds);
}

bool querySolidModel(const SolidModel& model, const SolidTransform& referenceTransform,
                     const Matrix& inv, const SolidBounds& worldPlacementBounds,
                     const SolidAcceleration* acceleration) {
    const Vec center = (vec(worldPlacementBounds.min) + vec(worldPlacementBounds.max)) * .5;
    const Vec half = (vec(worldPlacementBounds.max) - vec(worldPlacementBounds.min)) * .5;
    const Vec localCenter = apply(inv, center - vec(referenceTransform.translation));
    SolidBounds localBox;
    for (unsigned i = 0; i < 8; ++i) {
        const Vec corner{(i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z};
        include(localBox, narrow(localCenter + apply(inv, corner)));
    }
    roundOutward(localBox);
    for (std::size_t partIndex = 0; partIndex < model.collisionParts.size(); ++partIndex) {
        const auto& part = model.collisionParts[partIndex];
        validate(part.bounds);
        if (!solidBoundsOverlap(part.bounds, localBox)) continue;
        if (part.firstTriangle > model.collisionTriangles.size()
            || part.triangleCount > model.collisionTriangles.size() - part.firstTriangle)
            fail("invalid collision part range");
        const auto testTriangle = [&](std::size_t i) {
            const auto& t = model.collisionTriangles[i];
            SolidBounds triangleBounds;
            if (acceleration) triangleBounds = acceleration->triangleBounds[i];
            else { include(triangleBounds, t.a); include(triangleBounds, t.b); include(triangleBounds, t.c); }
            if (!solidBoundsOverlap(triangleBounds, localBox)) return false;
            const std::array<Vec, 3> triangle{{apply(referenceTransform.linear, vec(t.a) - localCenter),
                                             apply(referenceTransform.linear, vec(t.b) - localCenter),
                                             apply(referenceTransform.linear, vec(t.c) - localCenter)}};
            return triangleBox(triangle, half);
        };
        if (acceleration) {
            if (visitBvh(*acceleration, acceleration->parts[partIndex].root,
                    [&](const SolidBounds& bounds) { return solidBoundsOverlap(bounds, localBox); },
                    testTriangle)) return true;
        } else {
            for (std::size_t i = part.firstTriangle; i < part.firstTriangle + part.triangleCount; ++i)
                if (testTriangle(i)) return true;
        }
        if (interior(model, part, localCenter, acceleration, partIndex)) return true;
    }
    return false;
}
} // namespace

PreparedSolidReference prepareSolidReference(const SolidModel& model, const SolidTransform& transform) {
    validate(transform); validateSolidModel(model);
    PreparedSolidReference reference;
    reference.model = &model;
    reference.transform = transform;
    reference.worldCollisionBounds = transformSolidBounds(model.collisionBounds, transform);
    reference.inverseLinear = inverse(transform.linear);
    return reference;
}

bool intersectsSolidModel(const PreparedSolidReference& reference, const SolidBounds& worldPlacementBounds) {
    validate(worldPlacementBounds);
    if (!reference.model) fail("unprepared solid reference");
    if (!solidBoundsOverlap(reference.worldCollisionBounds, worldPlacementBounds)) return false;
    return querySolidModel(*reference.model, reference.transform, reference.inverseLinear, worldPlacementBounds,
                           accelerationFor(*reference.model));
}

bool intersectsSolidModel(const SolidModel& model, const SolidTransform& referenceTransform,
                          const SolidBounds& worldPlacementBounds) {
    validate(worldPlacementBounds); validate(referenceTransform);
    validateSolidModel(model);
    if (!solidBoundsOverlap(transformSolidBounds(model.collisionBounds, referenceTransform), worldPlacementBounds))
        return false;
    return querySolidModel(model, referenceTransform, inverse(referenceTransform.linear), worldPlacementBounds,
                           accelerationFor(model));
}

bool intersectsSolidModelUnaccelerated(const SolidModel& model, const SolidTransform& referenceTransform,
                                      const SolidBounds& worldPlacementBounds) {
    validate(worldPlacementBounds); validate(referenceTransform);
    validateSolidModel(model);
    if (!solidBoundsOverlap(transformSolidBounds(model.collisionBounds, referenceTransform), worldPlacementBounds))
        return false;
    return querySolidModel(model, referenceTransform, inverse(referenceTransform.linear), worldPlacementBounds, nullptr);
}
