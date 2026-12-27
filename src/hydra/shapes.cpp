// Turns implicit surfaces and basis curves into meshes before the delegate
// sees them, so materials, instancing and primvars need no second path.
#include "pxr/base/gf/rotation.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/tf/envSetting.h"
#include "pxr/imaging/hd/basisCurvesSchema.h"
#include "pxr/imaging/hd/capsuleSchema.h"
#include "pxr/imaging/hd/coneSchema.h"
#include "pxr/imaging/hd/cubeSchema.h"
#include "pxr/imaging/hd/cylinderSchema.h"
#include "pxr/imaging/hd/basisCurvesTopologySchema.h"
#include "pxr/imaging/hd/filteringSceneIndex.h"
#include "pxr/imaging/hd/lazyContainerDataSource.h"
#include "pxr/imaging/hd/meshSchema.h"
#include "pxr/imaging/hd/meshTopologySchema.h"
#include "pxr/imaging/hd/overlayContainerDataSource.h"
#include "pxr/imaging/hd/planeSchema.h"
#include "pxr/imaging/hd/primvarSchema.h"
#include "pxr/imaging/hd/primvarsSchema.h"
#include "pxr/imaging/hd/retainedDataSource.h"
#include "pxr/imaging/hd/sceneIndexPlugin.h"
#include "pxr/imaging/hd/sceneIndexPluginRegistry.h"
#include "pxr/imaging/hd/sphereSchema.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/pxOsd/tokens.h"
#include <algorithm>
#include <cmath>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE
TF_DEFINE_ENV_SETTING(HDUE_CURVE_SIDES, 12, "Sides of a curve's tube; primvars:hdue:curveSides overrides it");
TF_DEFINE_ENV_SETTING(HDUE_CURVE_SEGMENTS, 10, "Segments of a cubic span; primvars:hdue:curveSegments overrides it");
namespace {
struct Sample {
    int index[4]{}; float weight[4]{};      // vertex primvars and points
    int varying[2]{}; float blend = 0;      // varying primvars
};
struct Curve { std::vector<Sample> samples; bool closed = false; };

Curve sampleCurve(int first, int count, int varyingFirst, bool cubic, const TfToken& basis, const TfToken& wrap, int segments) {
    Curve out;
    const bool periodic = wrap == HdTokens->periodic, bezier = cubic && basis == HdTokens->bezier, pinned = cubic && !bezier && wrap == HdTokens->pinned;
    const int spans = !cubic ? (periodic ? count : count - 1) : bezier ? (periodic ? count / 3 : (count - 1) / 3) : periodic ? count : pinned ? count - 1 : count - 3;
    if (spans < 1 || count < 2) return out;
    out.closed = periodic;
    const int steps = cubic ? segments : 1;
    const auto add = [&](int span, float t) {
        Sample s; float w[4]; const float u = 1 - t; int from;
        if (!cubic) { from = span; w[0] = u; w[1] = t; w[2] = w[3] = 0; }
        else if (bezier) { from = span * 3; w[0] = u * u * u; w[1] = 3 * u * u * t; w[2] = 3 * u * t * t; w[3] = t * t * t; }
        else {
            from = periodic ? span : pinned ? span - 1 : span;
            if (basis == HdTokens->bspline) { w[0] = u * u * u / 6; w[1] = (3 * t * t * t - 6 * t * t + 4) / 6; w[2] = (-3 * t * t * t + 3 * t * t + 3 * t + 1) / 6; w[3] = t * t * t / 6; }
            else { w[0] = .5f * (-t * t * t + 2 * t * t - t); w[1] = .5f * (3 * t * t * t - 5 * t * t + 2); w[2] = .5f * (-3 * t * t * t + 4 * t * t + t); w[3] = .5f * (t * t * t - t * t); }
        }
        // A pinned end continues in a straight line past the last point.
        if (pinned && from < 0) { w[1] += 2 * w[0]; w[2] -= w[0]; w[0] = 0; }
        if (pinned && from + 3 >= count) { w[2] += 2 * w[3]; w[1] -= w[3]; w[3] = 0; }
        for (int k = 0; k < 4; ++k) { s.index[k] = first + (periodic ? (from + k) % count : std::clamp(from + k, 0, count - 1)); s.weight[k] = w[k]; }
        s.varying[0] = varyingFirst + span; s.varying[1] = varyingFirst + (periodic ? (span + 1) % spans : span + 1); s.blend = t;
        out.samples.push_back(s);
    };
    for (int span = 0; span < spans; ++span) for (int k = 0; k < steps; ++k) add(span, float(k) / steps);
    if (!periodic) add(spans - 1, 1);
    return out;
}
int varyingCount(int count, bool cubic, const TfToken& basis, const TfToken& wrap) {
    const bool periodic = wrap == HdTokens->periodic;
    if (!cubic) return count;
    if (basis == HdTokens->bezier) return periodic ? count / 3 : (count - 1) / 3 + 1;
    return periodic || wrap == HdTokens->pinned ? count : std::max(0, count - 2);
}
struct Tube {
    VtIntArray counts, indices;
    std::vector<Sample> vertex;     // source of every mesh vertex
    std::vector<int> face;          // curve of every face
    VtVec3fArray points, normals; bool ribbon = false;
};
template <class T> T mix(const VtArray<T>& values, const Sample& s, bool varying) {
    const auto at = [&](int i) { return values[std::min<size_t>(size_t(std::max(i, 0)), values.size() - 1)]; };
    if (varying) return T(at(s.varying[0]) * (1 - s.blend) + at(s.varying[1]) * s.blend);
    T out = T(at(s.index[0]) * s.weight[0]);
    for (int k = 1; k < 4; ++k) out += T(at(s.index[k]) * s.weight[k]);
    return out;
}
VtValue valueOf(const HdSampledDataSourceHandle& source) { return source ? source->GetValue(0) : VtValue(); }
template <class T> VtArray<T> arrayOf(const VtValue& value) {
    if (value.IsHolding<VtArray<T>>()) return value.UncheckedGet<VtArray<T>>();
    if (value.IsHolding<T>()) return VtArray<T>(1, value.UncheckedGet<T>());
    return {};
}
struct Named { VtValue value; TfToken interpolation; };
Named primvar(const HdPrimvarsSchema& all, const TfToken& name) {
    const auto p = all.GetPrimvar(name); if (!p) return {};
    const auto kind = p.GetInterpolation();
    return {valueOf(p.GetFlattenedPrimvarValue()), kind ? kind->GetTypedValue(0) : HdPrimvarSchemaTokens->constant};
}
int option(const HdPrimvarsSchema& all, const char* name, int fallback, int low, int high) {
    const auto v = primvar(all, TfToken(name)).value; int n = fallback;
    if (v.CanCast<int>()) n = VtValue::Cast<int>(v).UncheckedGet<int>();
    else if (const auto a = arrayOf<int>(v); !a.empty()) n = a[0];
    return std::clamp(n, low, high);
}
// The generic form of a primvar of a curve on the mesh made from it.
template <class T> bool remap(const Named& in, const Tube& tube, VtValue& out, TfToken& kind) {
    if (!in.value.IsHolding<VtArray<T>>()) return false;
    const auto& v = in.value.UncheckedGet<VtArray<T>>(); if (v.empty()) return false;
    const bool uniform = in.interpolation == HdPrimvarSchemaTokens->uniform, varying = in.interpolation == HdPrimvarSchemaTokens->varying;
    VtArray<T> result(uniform ? tube.face.size() : tube.vertex.size()); auto* data = result.data();
    if (uniform) for (size_t i = 0; i < tube.face.size(); ++i) data[i] = v[std::min<size_t>(size_t(tube.face[i]), v.size() - 1)];
    else for (size_t i = 0; i < tube.vertex.size(); ++i) data[i] = mix(v, tube.vertex[i], varying);
    out = VtValue(result); kind = uniform ? HdPrimvarSchemaTokens->uniform : HdPrimvarSchemaTokens->vertex; return true;
}
GfVec3f perpendicular(const GfVec3f& t) {
    const GfVec3f a = std::abs(t[0]) < .8f ? GfVec3f(1, 0, 0) : GfVec3f(0, 1, 0);
    return GfCross(t, a).GetNormalized();
}
Tube build(const HdContainerDataSourceHandle& prim, const HdPrimvarsSchema& primvars) {
    Tube out;
    const auto topology = HdBasisCurvesSchema::GetFromParent(prim).GetTopology(); if (!topology) return out;
    const auto token = [](const HdTokenDataSourceHandle& h, const TfToken& fallback) { return h ? h->GetTypedValue(0) : fallback; };
    const auto type = token(topology.GetType(), HdTokens->linear), basis = token(topology.GetBasis(), HdTokens->bezier), wrap = token(topology.GetWrap(), HdTokens->nonperiodic);
    const auto counts = topology.GetCurveVertexCounts() ? topology.GetCurveVertexCounts()->GetTypedValue(0) : VtIntArray();
    const auto curveIndices = topology.GetCurveIndices() ? topology.GetCurveIndices()->GetTypedValue(0) : VtIntArray();
    const auto points = arrayOf<GfVec3f>(primvar(primvars, HdTokens->points).value); if (points.empty()) return out;
    const auto widthValue = primvar(primvars, HdTokens->widths); const auto widths = arrayOf<float>(widthValue.value);
    const auto normalValue = primvar(primvars, HdTokens->normals); const auto facing = arrayOf<GfVec3f>(normalValue.value);
    const bool cubic = type == HdTokens->cubic; out.ribbon = !facing.empty();
    int defaultSides = TfGetEnvSetting(HDUE_CURVE_SIDES), defaultSegments = TfGetEnvSetting(HDUE_CURVE_SEGMENTS);
    // Hair and grass: many curves, each a few pixels wide.
    while (points.size() * size_t(defaultSides) * size_t(cubic ? defaultSegments : 1) > 4000000 && (defaultSides > 3 || (cubic && defaultSegments > 2))) {
        if (defaultSides > 3) --defaultSides;
        if (cubic && defaultSegments > 2) --defaultSegments;
    }
    const int sides = out.ribbon ? 2 : option(primvars, "hdue:curveSides", defaultSides, 3, 64);
    const int segments = option(primvars, "hdue:curveSegments", defaultSegments, 1, 64);
    const auto pick = [](const auto& values, const TfToken& kind, const Sample& s, size_t curve) {
        if (kind == HdPrimvarSchemaTokens->constant) return values[0];
        if (kind == HdPrimvarSchemaTokens->uniform) return values[std::min(curve, values.size() - 1)];
        return mix(values, s, kind == HdPrimvarSchemaTokens->varying);
    };
    int first = 0, varying = 0;
    const auto put = [&](const Sample& s, const GfVec3f& p, const GfVec3f& n) { out.vertex.push_back(s); out.points.push_back(p); out.normals.push_back(n); };
    const auto quad = [&](int a, int b, int c, int d, size_t curve) { out.counts.push_back(4); for (int i : {a, b, c, d}) out.indices.push_back(i); out.face.push_back(int(curve)); };
    for (size_t curve = 0; curve < counts.size(); ++curve) {
        auto line = sampleCurve(first, counts[curve], varying, cubic, basis, wrap, segments);
        first += counts[curve]; varying += varyingCount(counts[curve], cubic, basis, wrap);
        for (auto& s : line.samples) if (!curveIndices.empty()) for (int& i : s.index) i = size_t(i) < curveIndices.size() ? curveIndices[i] : 0;
        const int n = int(line.samples.size()); if (n < 2) continue;
        std::vector<GfVec3f> centre(n), tangent(n), side(n);
        for (int i = 0; i < n; ++i) centre[i] = mix(points, line.samples[i], false);
        const auto direction = [&](int a, int b) { return (centre[b] - centre[a]).GetNormalized(1e-12f); };
        for (int i = 0; i < n; ++i) {
            const int before = line.closed ? (i + n - 1) % n : std::max(i - 1, 0), after = line.closed ? (i + 1) % n : std::min(i + 1, n - 1);
            GfVec3f t = before == i ? direction(i, after) : after == i ? direction(before, i) : direction(before, i) + direction(i, after);
            if (t.GetLength() < 1e-6f) t = i ? tangent[i - 1] : GfVec3f(0, 0, 1);
            tangent[i] = t.GetNormalized();
        }
        const auto carry = [](const GfVec3f& v, const GfVec3f& from, const GfVec3f& to) {
            const GfVec3f moved = GfVec3f(GfRotation(GfVec3d(from), GfVec3d(to)).TransformDir(GfVec3d(v)));
            const GfVec3f flat = moved - to * GfDot(moved, to); return flat.GetLength() < 1e-6f ? perpendicular(to) : flat.GetNormalized();
        };
        side[0] = perpendicular(tangent[0]);
        for (int i = 1; i < n; ++i) side[i] = carry(side[i - 1], tangent[i - 1], tangent[i]);
        if (line.closed) {   // spread the remaining twist over the loop
            const auto end = carry(side[n - 1], tangent[n - 1], tangent[0]);
            const double twist = std::atan2(GfDot(GfCross(end, side[0]), tangent[0]), GfDot(end, side[0]));
            for (int i = 1; i < n; ++i) side[i] = GfVec3f(GfRotation(GfVec3d(tangent[i]), twist * 180 / M_PI * i / n).TransformDir(GfVec3d(side[i])));
        }
        const int base = int(out.points.size());
        for (int i = 0; i < n; ++i) {
            const auto& s = line.samples[i]; const float radius = .5f * (widths.empty() ? 1.f : pick(widths, widthValue.interpolation, s, curve));
            if (out.ribbon) {
                auto up = pick(facing, normalValue.interpolation, s, curve); up -= tangent[i] * GfDot(up, tangent[i]);
                up = up.GetLength() < 1e-6f ? side[i] : up.GetNormalized();
                const auto across = GfCross(up, tangent[i]) * radius;
                put(s, centre[i] + across, up); put(s, centre[i] - across, up); continue;
            }
            const auto other = GfCross(tangent[i], side[i]);
            for (int k = 0; k < sides; ++k) {
                const float a = float(2 * M_PI * k / sides); const auto normal = side[i] * std::cos(a) + other * std::sin(a);
                put(s, centre[i] + normal * radius, normal);
            }
        }
        const int rings = line.closed ? n : n - 1;
        for (int i = 0; i < rings; ++i) {
            const int a = base + i * sides, b = base + (i + 1) % n * sides;
            if (out.ribbon) quad(a, b, b + 1, a + 1, curve);
            else for (int k = 0; k < sides; ++k) quad(a + k, a + (k + 1) % sides, b + (k + 1) % sides, b + k, curve);
        }
        if (!line.closed && !out.ribbon) for (int end = 0; end < 2; ++end) {
            const int ring = base + (end ? (n - 1) * sides : 0), cap = int(out.points.size()); const auto& s = line.samples[end ? n - 1 : 0];
            for (int k = 0; k < sides; ++k) { const auto p = out.points[ring + k]; put(s, p, end ? tangent[n - 1] : -tangent[0]); }
            out.counts.push_back(sides); out.face.push_back(int(curve));
            for (int k = 0; k < sides; ++k) out.indices.push_back(cap + (end ? k : sides - 1 - k));
        }
    }
    return out;
}
// Solids along Z; hard edges have their own vertices.
Tube solid(const TfToken& type, const HdContainerDataSourceHandle& prim) {
    Tube out; TfToken axis = HdCylinderSchemaTokens->Z; constexpr int around = 64;
    const auto number = [](const HdDoubleDataSourceHandle& h, double fallback) { return h ? h->GetTypedValue(0) : fallback; };
    const auto ring = [&](double radius, double z, double normalRadius, double normalZ) {
        for (int k = 0; k <= around; ++k) {
            const double a = 2 * M_PI * k / around;
            out.points.push_back(GfVec3f(float(radius * std::cos(a)), float(radius * std::sin(a)), float(z)));
            out.normals.push_back(GfVec3f(float(normalRadius * std::cos(a)), float(normalRadius * std::sin(a)), float(normalZ)).GetNormalized());
        }
    };
    const auto join = [&] {   // the two last rings, lower one first
        const int b = int(out.points.size()) - around - 1, a = b - around - 1;
        for (int k = 0; k < around; ++k) { out.counts.push_back(4); for (int i : {a + k, a + k + 1, b + k + 1, b + k}) out.indices.push_back(i); }
    };
    const auto cap = [&](double radius, double z, bool top) {
        const int first = int(out.points.size()); ring(radius, z, 0, top ? 1 : -1); out.counts.push_back(around);
        for (int k = 0; k < around; ++k) out.indices.push_back(first + (top ? k : around - 1 - k));
    };
    // Part of a sphere, from latitude a to b, as rings.
    const auto dome = [&](double radius, double z, double a, double b, int steps, bool joined) {
        for (int i = 0; i <= steps; ++i) { const double t = a + (b - a) * i / steps; ring(radius * std::cos(t), z + radius * std::sin(t), std::cos(t), std::sin(t)); if (i || joined) join(); }
    };
    const auto direction = [&](const HdTokenDataSourceHandle& h) { if (h) axis = h->GetTypedValue(0); };
    if (type == HdPrimTypeTokens->sphere) dome(number(HdSphereSchema::GetFromParent(prim).GetRadius(), 1), 0, -M_PI / 2, M_PI / 2, 32, false);
    else if (type == HdPrimTypeTokens->cylinder) {
        const auto p = HdCylinderSchema::GetFromParent(prim); direction(p.GetAxis());
        const double r = number(p.GetRadius(), 1), top = number(p.GetRadiusTop(), r), bottom = number(p.GetRadiusBottom(), r), h = number(p.GetHeight(), 2);
        ring(bottom, -h / 2, h, bottom - top); ring(top, h / 2, h, bottom - top); join(); cap(bottom, -h / 2, false); cap(top, h / 2, true);
    } else if (type == HdPrimTypeTokens->cone) {
        const auto p = HdConeSchema::GetFromParent(prim); direction(p.GetAxis()); const double r = number(p.GetRadius(), 1), h = number(p.GetHeight(), 2);
        ring(r, -h / 2, h, r); ring(0, h / 2, h, r); join(); cap(r, -h / 2, false);
    } else if (type == HdPrimTypeTokens->capsule) {
        const auto p = HdCapsuleSchema::GetFromParent(prim); direction(p.GetAxis());
        const double r = number(p.GetRadius(), .5), top = number(p.GetRadiusTop(), r), bottom = number(p.GetRadiusBottom(), r), h = number(p.GetHeight(), 1);
        dome(bottom, -h / 2, -M_PI / 2, 0, 16, false); dome(top, h / 2, 0, M_PI / 2, 16, true);
    } else if (type == HdPrimTypeTokens->cube) {
        const float r = float(number(HdCubeSchema::GetFromParent(prim).GetSize(), 2)) / 2;
        for (int k = 0; k < 3; ++k) for (int side = -1; side <= 1; side += 2) {
            const int first = int(out.points.size()); out.counts.push_back(4);
            for (int c = 0; c < 4; ++c) { GfVec3f v, n(0); v[k] = side * r; v[(k + 1) % 3] = (c == 1 || c == 2 ? r : -r); v[(k + 2) % 3] = c > 1 ? r : -r; n[k] = float(side); out.points.push_back(v); out.normals.push_back(n); out.indices.push_back(first + (side > 0 ? c : 3 - c)); }
        }
    } else {
        const auto p = HdPlaneSchema::GetFromParent(prim); direction(p.GetAxis()); out.ribbon = !p.GetDoubleSided() || p.GetDoubleSided()->GetTypedValue(0);
        // Width runs along X and length along Y, or Z where the axis is X or Y.
        const float w = float(number(p.GetWidth(), 2)) / 2, l = float(number(p.GetLength(), 2)) / 2; out.counts.push_back(4);
        const float x = axis == HdCylinderSchemaTokens->Z ? w : l, y = axis == HdCylinderSchemaTokens->Z ? l : w;
        for (int c = 0; c < 4; ++c) { out.points.push_back(GfVec3f(c == 1 || c == 2 ? x : -x, c > 1 ? y : -y, 0)); out.normals.push_back(GfVec3f(0, 0, 1)); out.indices.push_back(c); }
    }
    if (axis != HdCylinderSchemaTokens->Z) for (auto* values : {&out.points, &out.normals}) for (auto& v : *values) v = axis == HdCylinderSchemaTokens->X ? GfVec3f(v[2], v[0], v[1]) : GfVec3f(v[1], v[2], v[0]);
    return out;
}
HdContainerDataSourceHandle meshFrom(const TfToken& type, const HdContainerDataSourceHandle& prim) {
    const auto primvars = HdPrimvarsSchema::GetFromParent(prim);
    const auto tube = type == HdPrimTypeTokens->basisCurves ? build(prim, primvars) : solid(type, prim);
    std::vector<TfToken> names; std::vector<HdDataSourceBaseHandle> values;
    const auto add = [&](const TfToken& name, const VtValue& value, const TfToken& kind, const HdTokenDataSourceHandle& role) {
        names.push_back(name);
        values.push_back(HdPrimvarSchema::Builder().SetPrimvarValue(HdRetainedSampledDataSource::New(value)).SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(kind)).SetRole(role).Build());
    };
    add(HdTokens->points, VtValue(tube.points), HdPrimvarSchemaTokens->vertex, HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->point));
    add(HdTokens->normals, VtValue(tube.normals), HdPrimvarSchemaTokens->vertex, HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->normal));
    for (const auto& name : primvars.GetPrimvarNames()) {
        if (name == HdTokens->points || name == HdTokens->normals || name == HdTokens->widths) continue;
        const auto in = primvar(primvars, name); VtValue value = in.value; TfToken kind = in.interpolation; if (value.IsEmpty()) continue;
        if (kind != HdPrimvarSchemaTokens->constant && kind != HdPrimvarSchemaTokens->instance &&
            !(remap<float>(in, tube, value, kind) || remap<GfVec2f>(in, tube, value, kind) || remap<GfVec3f>(in, tube, value, kind) || remap<GfVec4f>(in, tube, value, kind))) continue;
        add(name, value, kind, primvars.GetPrimvar(name).GetRole());
    }
    const auto topology = HdMeshTopologySchema::Builder()
        .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(tube.counts))
        .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(tube.indices)).Build();
    const auto mesh = HdMeshSchema::Builder().SetTopology(topology)
        .SetSubdivisionScheme(HdRetainedTypedSampledDataSource<TfToken>::New(PxOsdOpenSubdivTokens->none))
        .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(tube.ribbon)).Build();
    return HdRetainedContainerDataSource::New(HdMeshSchemaTokens->mesh, mesh, HdPrimvarsSchemaTokens->primvars,
        HdRetainedContainerDataSource::New(names.size(), names.data(), values.data()));
}

bool shapeType(const TfToken& type) {
    return type == HdPrimTypeTokens->basisCurves || type == HdPrimTypeTokens->capsule || type == HdPrimTypeTokens->cone || type == HdPrimTypeTokens->cube ||
        type == HdPrimTypeTokens->cylinder || type == HdPrimTypeTokens->plane || type == HdPrimTypeTokens->sphere;
}
TF_DECLARE_REF_PTRS(ShapesSceneIndex);
class ShapesSceneIndex final : public HdSingleInputFilteringSceneIndexBase {
public:
    static ShapesSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& input) { return TfCreateRefPtr(new ShapesSceneIndex(input)); }
    HdSceneIndexPrim GetPrim(const SdfPath& path) const override {
        auto prim = _GetInputSceneIndex()->GetPrim(path);
        if (!shapeType(prim.primType) || !prim.dataSource) return prim;
        static const HdContainerDataSourceHandle block = HdRetainedContainerDataSource::New(HdPrimvarsSchemaTokens->primvars, HdBlockDataSource::New());
        const auto input = prim.dataSource; const auto type = prim.primType;
        prim.primType = HdPrimTypeTokens->mesh;
        prim.dataSource = HdOverlayContainerDataSource::New(HdLazyContainerDataSource::New([type, input] { return meshFrom(type, input); }), block, input);
        return prim;
    }
    SdfPathVector GetChildPrimPaths(const SdfPath& path) const override { return _GetInputSceneIndex()->GetChildPrimPaths(path); }
protected:
    explicit ShapesSceneIndex(const HdSceneIndexBaseRefPtr& input) : HdSingleInputFilteringSceneIndexBase(input) {}
    void _PrimsAdded(const HdSceneIndexBase&, const HdSceneIndexObserver::AddedPrimEntries& entries) override {
        auto changed = entries; for (auto& e : changed) if (shapeType(e.primType)) e.primType = HdPrimTypeTokens->mesh;
        _SendPrimsAdded(changed);
    }
    void _PrimsRemoved(const HdSceneIndexBase&, const HdSceneIndexObserver::RemovedPrimEntries& entries) override { _SendPrimsRemoved(entries); }
    void _PrimsDirtied(const HdSceneIndexBase&, const HdSceneIndexObserver::DirtiedPrimEntries& entries) override {
        static const HdDataSourceLocatorSet shape{HdBasisCurvesSchema::GetDefaultLocator(), HdCapsuleSchema::GetDefaultLocator(), HdConeSchema::GetDefaultLocator(), HdCubeSchema::GetDefaultLocator(),
            HdCylinderSchema::GetDefaultLocator(), HdPlaneSchema::GetDefaultLocator(), HdSphereSchema::GetDefaultLocator(), HdPrimvarsSchema::GetDefaultLocator()};
        auto changed = entries;
        for (auto& e : changed) if (e.dirtyLocators.Intersects(shape) && shapeType(_GetInputSceneIndex()->GetPrim(e.primPath).primType)) {
            e.dirtyLocators.insert(HdMeshSchema::GetDefaultLocator()); e.dirtyLocators.insert(HdPrimvarsSchema::GetDefaultLocator());
        }
        _SendPrimsDirtied(changed);
    }
};
}

class HdUESceneIndexPlugin final : public HdSceneIndexPlugin {
protected:
    HdSceneIndexBaseRefPtr _AppendSceneIndex(const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle&) override {
        return ShapesSceneIndex::New(input);
    }
};
TF_REGISTRY_FUNCTION(TfType) { HdSceneIndexPluginRegistry::Define<HdUESceneIndexPlugin>(); }
TF_REGISTRY_FUNCTION(HdSceneIndexPlugin) {
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer("Unreal Engine (hdUE)", TfToken("HdUESceneIndexPlugin"), nullptr, 0, HdSceneIndexPluginRegistry::InsertionOrderAtStart);
}
PXR_NAMESPACE_CLOSE_SCOPE
