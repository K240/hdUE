#pragma once
#include "pxr/pxr.h"
#include "pxr/imaging/hd/instancer.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/vt/value.h"
#include <map>
#include <mutex>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE
// Point instancers and native USD instances, nested to any depth.
class HdUEInstancer final : public HdInstancer {
public:
    HdUEInstancer(HdSceneDelegate* delegate, const SdfPath& id) : HdInstancer(delegate, id) {}
    void Sync(HdSceneDelegate*, HdRenderParam*, HdDirtyBits*) override;
    struct Instances { std::vector<GfMatrix4d> transforms; std::vector<GfVec3f> colors; };
    // World transforms of a prototype without its own transform. The colors
    // come from the named instance primvar, or stay empty.
    Instances instances(const SdfPath& prototype, const std::string& colorPrimvar);
private:
    std::mutex mutex_;
    std::map<TfToken, VtValue> values_;
};
PXR_NAMESPACE_CLOSE_SCOPE
