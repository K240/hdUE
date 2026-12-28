#include "instancer.h"
#include "pxr/imaging/hd/changeTracker.h"
#include "pxr/imaging/hd/renderIndex.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/base/gf/quatd.h"
#include "pxr/base/gf/quatf.h"
#include "pxr/base/gf/quath.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/base/work/loops.h"

PXR_NAMESPACE_OPEN_SCOPE
void HdUEInstancer::Sync(HdSceneDelegate* delegate, HdRenderParam*, HdDirtyBits* bits) {
    _UpdateInstancer(delegate, bits);
    if (HdChangeTracker::IsAnyPrimvarDirty(*bits, GetId())) {
        std::lock_guard lock(mutex_);
        values_.clear();
        for (const auto& p : delegate->GetPrimvarDescriptors(GetId(), HdInterpolationInstance)) values_[p.name] = delegate->Get(GetId(), p.name);
    }
}
HdUEInstancer::Instances HdUEInstancer::instances(const SdfPath& prototype, const std::string& colorPrimvar) {
    auto* delegate = GetDelegate();
    const auto root = delegate->GetInstancerTransform(GetId());
    const auto indices = delegate->GetInstanceIndices(GetId(), prototype);
    Instances local; local.transforms.assign(indices.size(), root);
    {
        std::lock_guard lock(mutex_);
        const auto each = [&](const TfToken& name, auto type, const auto& apply) {
            using Array = VtArray<decltype(type)>;
            const auto it = values_.find(name);
            if (it == values_.end() || !it->second.IsHolding<Array>()) return;
            const auto& array = it->second.UncheckedGet<Array>();
            WorkParallelForN(indices.size(), [&](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i) if (indices[i] >= 0 && size_t(indices[i]) < array.size()) apply(i, array[indices[i]]);
            });
        };
        // Row vectors: matrix, scale, rotation, translation, instancer.
        const auto before = [&](size_t i, const GfMatrix4d& m) { local.transforms[i] = m * local.transforms[i]; };
        each(HdInstancerTokens->instanceTranslations, GfVec3f(), [&](size_t i, const GfVec3f& v) { before(i, GfMatrix4d(1).SetTranslate(GfVec3d(v))); });
        each(HdInstancerTokens->instanceTranslations, GfVec3d(), [&](size_t i, const GfVec3d& v) { before(i, GfMatrix4d(1).SetTranslate(v)); });
        each(HdInstancerTokens->instanceRotations, GfQuath(), [&](size_t i, const GfQuath& q) { before(i, GfMatrix4d(1).SetRotate(GfQuatd(q).GetNormalized())); });
        each(HdInstancerTokens->instanceRotations, GfQuatf(), [&](size_t i, const GfQuatf& q) { before(i, GfMatrix4d(1).SetRotate(GfQuatd(q).GetNormalized())); });
        each(HdInstancerTokens->instanceRotations, GfVec4f(), [&](size_t i, const GfVec4f& q) { before(i, GfMatrix4d(1).SetRotate(GfQuatd(q[0], q[1], q[2], q[3]).GetNormalized())); });
        each(HdInstancerTokens->instanceScales, GfVec3f(), [&](size_t i, const GfVec3f& v) { before(i, GfMatrix4d(1).SetScale(GfVec3d(v))); });
        each(HdInstancerTokens->instanceScales, GfVec3d(), [&](size_t i, const GfVec3d& v) { before(i, GfMatrix4d(1).SetScale(v)); });
        each(HdInstancerTokens->instanceTransforms, GfMatrix4d(), [&](size_t i, const GfMatrix4d& m) { before(i, m); });
        if (const auto it = values_.find(TfToken(colorPrimvar)); it != values_.end() && !it->second.IsEmpty()) {
            local.colors.assign(indices.size(), GfVec3f(1));
            each(it->first, GfVec3f(), [&](size_t i, const GfVec3f& c) { local.colors[i] = c; });
            each(it->first, GfVec4f(), [&](size_t i, const GfVec4f& c) { local.colors[i] = GfVec3f(c[0], c[1], c[2]); });
        }
    }
    if (GetParentId().IsEmpty()) return local;
    auto* parent = dynamic_cast<HdUEInstancer*>(delegate->GetRenderIndex().GetInstancer(GetParentId()));
    if (!parent) return local;
    const auto outer = parent->instances(GetId(), colorPrimvar);
    Instances all; all.transforms.reserve(outer.transforms.size() * local.transforms.size());
    const bool inner = !local.colors.empty();
    for (size_t i = 0; i < outer.transforms.size(); ++i) for (size_t j = 0; j < local.transforms.size(); ++j) {
        all.transforms.push_back(local.transforms[j] * outer.transforms[i]);
        if (inner) all.colors.push_back(local.colors[j]); else if (!outer.colors.empty()) all.colors.push_back(outer.colors[i]);
    }
    return all;
}
PXR_NAMESPACE_CLOSE_SCOPE
