#include "delegate.h"
#include "pxr/imaging/hd/mesh.h"
#include "pxr/imaging/hd/meshUtil.h"
#include "pxr/imaging/hd/material.h"
#include "pxr/imaging/hd/light.h"
#include "pxr/imaging/hd/sceneDelegate.h"
#include "pxr/imaging/hd/tokens.h"
#include "pxr/imaging/glf/simpleLight.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/usd/usdLux/blackbody.h"
#include <cmath>
#include <algorithm>
#include "geom_subsets.h"
#include "mesh_normals.h"
#include "surface_settings.h"
#include "wet_mask.h"
#include "instancer.h"
#include "pxr/base/tf/getenv.h"
#include "pxr/imaging/hd/renderIndex.h"

PXR_NAMESPACE_OPEN_SCOPE
namespace {
template<class T> T value(const VtValue& v, T fallback) { return v.IsHolding<T>() ? v.UncheckedGet<T>() : fallback; }
HdInterpolation interpolation(HdSceneDelegate* delegate, const SdfPath& id, const TfToken& name) {
    for (int i = 0; i < HdInterpolationCount; ++i)
        for (const auto& p : delegate->GetPrimvarDescriptors(id, HdInterpolation(i))) if (p.name == name) return HdInterpolation(i);
    return HdInterpolationConstant;
}
template<class T> std::vector<T> expanded(HdSceneDelegate* delegate, const SdfPath& id, const TfToken& name,
    const VtVec3iArray& triangles, const VtIntArray& parameters, HdMeshUtil& util, HdType type) {
    const auto raw = delegate->Get(id, name);
    if (!raw.IsHolding<VtArray<T>>()) return {};
    const auto& array = raw.UncheckedGet<VtArray<T>>();
    if (array.empty()) return {};
    const auto domain = interpolation(delegate, id, name);
    VtArray<T> faceValues;
    if (domain == HdInterpolationFaceVarying) {
        VtValue output;
        const auto result = util.ComputeTriangulatedFaceVaryingPrimvar(array.cdata(), int(array.size()), type, &output);
        if (result == HdMeshComputationResult::Error) return {};
        faceValues = result == HdMeshComputationResult::Unchanged ? array : value(output, VtArray<T>());
    }
    std::vector<T> out;
    out.reserve(triangles.size() * 3);
    for (size_t tri = 0; tri < triangles.size(); ++tri) for (int corner : {0, 1, 2}) {
        const size_t index = domain == HdInterpolationFaceVarying ? tri * 3 + corner :
            domain == HdInterpolationConstant ? 0 : domain == HdInterpolationUniform ?
            size_t(HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(parameters[tri])) : size_t(triangles[tri][corner]);
        const auto& source = domain == HdInterpolationFaceVarying ? faceValues : array;
        if (index >= source.size()) return {};
        out.push_back(source[index]);
    }
    return out;
}
class Mesh final : public HdMesh {
    std::set<std::string> emitted_;
    HdMeshTopology maskTopology_;
    VtVec3iArray maskTriangles_;
    VtIntArray maskParameters_;
    size_t pointCount_=0;
public:
    explicit Mesh(const SdfPath& id) : HdMesh(id) {}
    HdDirtyBits GetInitialDirtyBitsMask() const override { return HdChangeTracker::AllDirty; }
    void Sync(HdSceneDelegate* delegate, HdRenderParam* param, HdDirtyBits* bits, const TfToken&) override {
        auto* state = static_cast<HdUEState*>(param);
        state->syncing();
        _UpdateInstancer(delegate, bits);
        HdUEMeshData mesh;
        mesh.id = GetId().GetString();
        mesh.sourceId = mesh.id;
        mesh.scenePath = delegate->GetScenePrimPath(GetId(), -1).GetString();
        mesh.bindingPath = mesh.scenePath;
        mesh.material = delegate->GetMaterialId(GetId()).GetString();
        mesh.transform = delegate->GetTransform(GetId());
        mesh.visible = delegate->GetVisible(GetId());
        mesh.doubleSided = delegate->GetDoubleSided(GetId());
        mesh.sceneAsset = value(delegate->Get(GetId(), TfToken("hdue:asset")), std::string());
        if (!mesh.sceneAsset.empty() && SdfPath(mesh.scenePath).GetName() == "__HdUEAssetProxy")
            mesh.scenePath = SdfPath(mesh.scenePath).GetParentPath().GetString();
        const auto points = value(delegate->Get(GetId(), HdTokens->points), VtVec3fArray());
        const auto topology = delegate->GetMeshTopology(GetId());
        HdMeshUtil util(&topology, GetId());
        VtVec3iArray triangles;
        VtIntArray parameters;
        util.ComputeTriangleIndices(&triangles, &parameters);
        maskTopology_=topology; maskTriangles_=triangles; maskParameters_=parameters; pointCount_=points.size();
        // The USD -> UE basis already reverses handedness. UE's clockwise
        // front faces must not receive a second index reversal.
        for (const auto& triangle : triangles) for (int corner : {0, 1, 2}) {
            if (triangle[corner] < 0 || size_t(triangle[corner]) >= points.size()) { TF_RUNTIME_ERROR("Invalid mesh index at %s", GetId().GetText()); return; }
            mesh.points.push_back(points[triangle[corner]]);
        }
        mesh.normals = expanded<GfVec3f>(delegate, GetId(), HdTokens->normals, triangles, parameters, util, HdTypeFloatVec3);
        if (mesh.normals.size() != mesh.points.size()) mesh.normals.resize(mesh.points.size(), GfVec3f(0));
        if (std::any_of(mesh.normals.begin(),mesh.normals.end(),[](const auto& normal) {return normal.GetLengthSq()<1e-12f;})) {
            try {
                const auto smooth=HdUEComputeSmoothNormals(points,triangles);
                for (size_t i=0;i<mesh.normals.size();++i)
                    if (mesh.normals[i].GetLengthSq()<1e-12f) mesh.normals[i]=smooth[i];
            } catch (const std::invalid_argument& error) { TF_RUNTIME_ERROR("%s at %s",error.what(),GetId().GetText()); return; }
        }
        std::shared_ptr<const VtDictionary> selectedBindings;
        { std::lock_guard lock(state->mutex); selectedBindings=state->wetBindings; }
        const auto& wetBindings=*selectedBindings;
        std::set<std::string> maskNames;
        const auto needMask = [&](const std::string& path) {
            HdUEMeshData target; target.bindingPath=path;
            const auto name=HdUEWetValue<std::string>(HdUEWetSettings(wetBindings,target),"maskPrimvar","");
            if (!name.empty()) maskNames.insert(name);
        };
        needMask(mesh.scenePath);
        for (const auto& subset : topology.GetGeomSubsets()) needMask(SdfPath(mesh.scenePath).AppendChild(subset.id.GetNameToken()).GetString());
        for (const auto& name : maskNames) {
            const TfToken token(name);
            const auto raw=delegate->Get(GetId(),token);
            const auto domain=interpolation(delegate,GetId(),token);
            try { mesh.masks[name]=HdUEExpandWetMask(raw,domain,points.size(),topology,triangles,parameters,util); }
            catch (const std::invalid_argument& error) { mesh.maskErrors[name]=name+": "+error.what(); }
        }
        if (TfGetenvBool("HDUE_TRACE_SCENE",false)) TF_STATUS("hdUE wet sync %s scene=%s requested=%zu masks=%zu",GetId().GetText(),mesh.scenePath.c_str(),maskNames.size(),mesh.masks.size());
        // A binding whose target Hydra does not know falls back as well.
        if (!mesh.material.empty() && !delegate->GetRenderIndex().GetSprim(HdPrimTypeTokens->material, SdfPath(mesh.material))) {
            mesh.notes.push_back({"material-missing", "binds " + mesh.material + ", which has no surface the renderer can read; its display color is used."});
            mesh.material.clear();
        }
        std::string instanceColor;
        if (!GetInstancerId().IsEmpty()) {
            HdInstancer::_SyncInstancerAndParents(delegate->GetRenderIndex(), GetInstancerId());
            mesh.instanced = true;
            if (auto* instancer = dynamic_cast<HdUEInstancer*>(delegate->GetRenderIndex().GetInstancer(GetInstancerId()))) {
                instanceColor = HdTokens->displayColor.GetString();
                if (!mesh.material.empty()) { std::lock_guard lock(state->mutex); const auto it = state->materials.find(mesh.material); instanceColor = it == state->materials.end() ? "" : it->second.colorPrimvar; }
                // A color on the prototype is the stronger opinion.
                if (!instanceColor.empty()) for (int i = 0; i < HdInterpolationCount; ++i)
                    for (const auto& p : delegate->GetPrimvarDescriptors(GetId(), HdInterpolation(i))) if (p.name == instanceColor && i != HdInterpolationInstance) { instanceColor.clear(); break; }
                auto result = instancer->instances(GetId(), instanceColor);
                mesh.instances = std::move(result.transforms); mesh.instanceColors = std::move(result.colors);
                const auto shears = [](const GfMatrix4d& m) {
                    const GfVec3d x = m.GetRow3(0), y = m.GetRow3(1), z = m.GetRow3(2); const double a = x.GetLength(), b = y.GetLength(), c = z.GetLength();
                    return std::abs(GfDot(x, y)) > 1e-3 * a * b || std::abs(GfDot(y, z)) > 1e-3 * b * c || std::abs(GfDot(x, z)) > 1e-3 * a * c;
                };
                // The prototype's own transform goes to the instances, or to
                // the vertices when a scaled instance would shear it.
                const auto& local = mesh.transform; size_t sheared = 0;
                if (!std::any_of(mesh.instances.begin(), mesh.instances.end(), [&](const auto& m) { return shears(local * m); })) {
                    for (auto& m : mesh.instances) m = local * m;
                    mesh.transform = GfMatrix4d(1);
                } else sheared = size_t(std::count_if(mesh.instances.begin(), mesh.instances.end(), shears));
                if (sheared) mesh.notes.push_back({"instance-shear", std::to_string(sheared) + " instances are sheared, which Unreal instances cannot represent; the shear is dropped. Avoid nonuniform scale above a rotation."});
            }
        }
        // Without a material, the display primvars are the material.
        const bool unbound = mesh.material.empty() && mesh.sceneAsset.empty();
        HdUEMaterialData display;
        if (unbound) {
            display.id = mesh.material = mesh.id + ".displayColor"; display.source = "displayColor";
            const auto color = value(delegate->Get(GetId(), HdTokens->displayColor), VtVec3fArray());
            const auto opacity = value(delegate->Get(GetId(), HdTokens->displayOpacity), VtFloatArray());
            const auto varies = [](const auto& array) { return std::any_of(array.begin(), array.end(), [&](const auto& v) { return v != array[0]; }); };
            if (!color.empty()) display.color = color[0];
            if (!opacity.empty() && std::isfinite(opacity[0])) display.opacity = std::clamp(opacity[0], 0.f, 1.f);
            if (varies(color) || !mesh.instanceColors.empty()) { display.colorPrimvar = HdTokens->displayColor.GetString(); display.color = GfVec3f(1); display.maps = true; }
            if (varies(opacity)) { display.vertexOpacity = display.maps = true; display.opacity = 1; }
            display.translucent = display.vertexOpacity || display.opacity < 1;
            HdUEFillConstants(display);
        }
        std::vector<HdUEMeshData> parts;
        try { parts = HdUEPartitionSubsets(std::move(mesh), topology, parameters); }
        catch (const std::invalid_argument& error) { TF_RUNTIME_ERROR("%s at %s", error.what(), GetId().GetText()); return; }
        // Corner values by primvar name; subsets may ask for different ones.
        std::map<std::string, std::vector<GfVec2f>> uvs;
        std::map<std::string, std::vector<GfVec3f>> colors;
        std::vector<float> opacities;
        const auto corners = [](const HdUEMeshData& part, const auto& source) {
            if (part.sourceCorners.empty()) return source;
            auto result = source; result.clear();
            if (!source.empty()) for (const auto corner : part.sourceCorners) result.push_back(source[corner]);
            return result;
        };
        const auto readUV = [&](const std::string& name) -> const std::vector<GfVec2f>& {
            const auto [entry, added] = uvs.try_emplace(name);
            if (added) entry->second = expanded<GfVec2f>(delegate, GetId(), TfToken(name), triangles, parameters, util, HdTypeFloatVec2);
            return entry->second;
        };
        const auto otherUV = [&]() -> std::string {
            for (int i = 0; i < HdInterpolationCount; ++i) for (const auto& p : delegate->GetPrimvarDescriptors(GetId(), HdInterpolation(i)))
                if (p.role == HdPrimvarRoleTokens->textureCoordinate && !readUV(p.name.GetString()).empty()) return p.name.GetString();
            return "";
        };
        for (auto& part : parts) {
            if (!part.sceneAsset.empty()) continue;
            std::string uvName = "st", colorName; bool opacity = false, textured = false;
            if (unbound && part.material == display.id) { colorName = display.colorPrimvar; opacity = display.vertexOpacity; }
            else {
                std::lock_guard lock(state->mutex);
                if (const auto it = state->materials.find(part.material); it != state->materials.end()) {
                    uvName = it->second.uvPrimvar; colorName = it->second.colorPrimvar; opacity = it->second.vertexOpacity;
                    for (const auto& texture : it->second.textures) textured |= !texture.file.empty();
                }
            }
            const auto* uv = &readUV(uvName);
            if (uv->empty()) {
                const std::string fallback = uvName != "st" && !readUV("st").empty() ? "st" : otherUV();
                if (!fallback.empty()) uv = &readUV(fallback);
                if (textured) part.notes.push_back({"uv-missing", "has no UV primvar '" + uvName + "'" + (fallback.empty() ? "; its images show a single texel." : "; '" + fallback + "' is used.")});
            }
            part.uv = corners(part, *uv);
            if (colorName.empty() && !opacity) continue;
            part.colors.assign(part.points.size(), GfVec4f(1));
            if (!colorName.empty() && part.instanceColors.empty()) {
                const auto [entry, added] = colors.try_emplace(colorName);
                if (added) {
                    entry->second = expanded<GfVec3f>(delegate, GetId(), TfToken(colorName), triangles, parameters, util, HdTypeFloatVec3);
                    if (entry->second.empty()) for (const auto& c : expanded<GfVec4f>(delegate, GetId(), TfToken(colorName), triangles, parameters, util, HdTypeFloatVec4))
                        entry->second.push_back(GfVec3f(c[0], c[1], c[2]));
                }
                const auto values = corners(part, entry->second);
                if (values.size() == part.colors.size()) for (size_t i = 0; i < values.size(); ++i) for (int c = 0; c < 3; ++c) part.colors[i][c] = values[i][c];
                else part.notes.push_back({"color-missing", "has no color primvar '" + colorName + "', which its material reads; white is used."});
            }
            if (opacity) {
                if (opacities.empty()) opacities = expanded<float>(delegate, GetId(), HdTokens->displayOpacity, triangles, parameters, util, HdTypeFloat);
                const auto values = corners(part, opacities);
                if (values.size() == part.colors.size()) for (size_t i = 0; i < values.size(); ++i) part.colors[i][3] = values[i];
            }
        }
        std::lock_guard lock(state->mutex);
        if (unbound) {
            const auto previous = state->materials.find(display.id);
            if (previous == state->materials.end() || previous->second.color != display.color || previous->second.opacity != display.opacity ||
                previous->second.colorPrimvar != display.colorPrimvar || previous->second.vertexOpacity != display.vertexOpacity) {
                state->materials[display.id] = display; state->dirtyMaterials.insert(display.id); ++state->revision;
            }
        }
        std::set<std::string> current;
        for (auto& part : parts) {
            const auto previous = state->meshes.find(part.id);
            const bool known = previous != state->meshes.end();
            const bool samePoints = known && previous->second.points == part.points;
            if (samePoints) part.pickMesh = previous->second.pickMesh;
            part.deforming = known && (previous->second.deforming || (!samePoints && previous->second.points.size() == part.points.size()));
            part.geometryDirty = !known || previous->second.geometryDirty || !samePoints || previous->second.normals != part.normals || previous->second.uv != part.uv || previous->second.colors != part.colors;
            const bool onlyNativeBounds = previous != state->meshes.end() && !part.sceneAsset.empty() &&
                previous->second.sceneAsset==part.sceneAsset && previous->second.transform==part.transform && previous->second.visible==part.visible;
            const bool meshChanged = !onlyNativeBounds && (previous == state->meshes.end() || part.geometryDirty || previous->second.instances != part.instances || previous->second.instanceColors != part.instanceColors ||
                previous->second.instanced != part.instanced || previous->second.transform != part.transform ||
                previous->second.material != part.material || previous->second.visible != part.visible || previous->second.sceneAsset != part.sceneAsset ||
                previous->second.doubleSided != part.doubleSided);
            const auto id = part.id;
            const bool maskChanged=previous==state->meshes.end() || previous->second.masks!=part.masks || previous->second.maskErrors!=part.maskErrors;
            state->meshes[id] = std::move(part);
            state->removed.erase(id);
            if (meshChanged) { state->dirtyMeshes.insert(id); ++state->revision; }
            else if (maskChanged) ++state->revision;
            current.insert(id);
        }
        for (const auto& id : emitted_) if (!current.count(id)) {
            state->meshes.erase(id); state->dirtyMeshes.erase(id); state->removed.insert(id); ++state->revision;
        }
        emitted_ = std::move(current);
        *bits = HdChangeTracker::Clean;
    }
    void RefreshSelectedMasks(HdSceneDelegate* delegate, HdUEState& state) const {
        // A renderer-setting edit does not change a scene-index data source.
        // Some hosts therefore do not run Rprim Sync for a new mask selector.
        // Fetch only that primvar from the synchronized Hydra delegate, using
        // the cached triangulation and subset corner mapping.
        std::lock_guard lock(state.mutex);
        const auto& bindings=*state.wetBindings;
        std::set<std::string> needed;
        for (const auto& id:emitted_) {
            const auto part=state.meshes.find(id); if (part==state.meshes.end()) continue;
            const auto name=HdUEWetValue<std::string>(HdUEWetSettings(bindings,part->second),"maskPrimvar","");
            if (!name.empty() && !part->second.masks.count(name) && !part->second.maskErrors.count(name)) needed.insert(name);
        }
        for (const auto& name:needed) {
            std::vector<float> values; std::string error;
            HdMeshUtil util(&maskTopology_,GetId());
            try { values=HdUEExpandWetMask(delegate->Get(GetId(),TfToken(name)),interpolation(delegate,GetId(),TfToken(name)),pointCount_,
                maskTopology_,maskTriangles_,maskParameters_,util); }
            catch (const std::invalid_argument& e) {error=name+": "+e.what();}
            for (const auto& id:emitted_) {
                auto part=state.meshes.find(id); if (part==state.meshes.end()) continue;
                if (!error.empty()) part->second.maskErrors[name]=error;
                else {
                    auto& mask=part->second.masks[name]; mask.clear(); mask.reserve(part->second.points.size());
                    for (size_t i=0;i<part->second.points.size();++i) mask.push_back(values.at(part->second.sourceCorners.empty()?i:part->second.sourceCorners[i]));
                }
            }
        }
    }
    void Finalize(HdRenderParam* param) override {
        auto* state = static_cast<HdUEState*>(param);
        for (const auto& id : emitted_) state->erase(id);
        state->erase(GetId().GetString() + ".displayColor");
    }
protected:
    void _InitRepr(const TfToken& token, HdDirtyBits*) override { _reprs.emplace_back(token, HdReprSharedPtr(new HdRepr())); }
    HdDirtyBits _PropagateDirtyBits(HdDirtyBits bits) const override { return bits; }
};
class Material final : public HdMaterial {
public:
    explicit Material(const SdfPath& id) : HdMaterial(id) {}
    HdDirtyBits GetInitialDirtyBitsMask() const override { return AllDirty; }
    void Sync(HdSceneDelegate* delegate, HdRenderParam* param, HdDirtyBits* bits) override {
        static_cast<HdUEState*>(param)->syncing();
        const auto data = HdUEReadMaterial(GetId().GetString(), delegate->GetMaterialResource(GetId()));
        auto* state = static_cast<HdUEState*>(param);
        std::lock_guard lock(state->mutex);
        const auto old = state->materials.find(data.id);
        // Meshes choose their UV set and colors by the material.
        if (old != state->materials.end() && state->renderIndex && (old->second.uvPrimvar != data.uvPrimvar ||
            old->second.colorPrimvar != data.colorPrimvar || old->second.vertexOpacity != data.vertexOpacity)) {
            std::set<std::string> users;
            for (const auto& [id, mesh] : state->meshes) if (mesh.material == data.id) users.insert(mesh.sourceId);
            for (const auto& id : users) state->renderIndex->GetChangeTracker().MarkRprimDirty(SdfPath(id), HdChangeTracker::DirtyPrimvar);
        }
        state->materials[data.id] = data; state->dirtyMaterials.insert(data.id); ++state->revision;
        *bits = Clean;
    }
    void Finalize(HdRenderParam* param) override { static_cast<HdUEState*>(param)->erase(GetId().GetString()); }
};
class Light final : public HdLight {
    uint32_t type_;
public:
    Light(const SdfPath& id, uint32_t type) : HdLight(id), type_(type) {}
    HdDirtyBits GetInitialDirtyBitsMask() const override { return AllDirty; }
    void Sync(HdSceneDelegate* delegate, HdRenderParam* param, HdDirtyBits* bits) override {
        static_cast<HdUEState*>(param)->syncing();
        HdUELightData data; data.id = GetId().GetString(); data.type = type_;
        data.transform = delegate->GetTransform(GetId()); data.visible = delegate->GetVisible(GetId());
        const auto get = [&](const char* name) { return delegate->GetLightParamValue(GetId(), TfToken(name)); };
        const auto applicationLight = get("params");
        data.viewer = applicationLight.IsHolding<GlfSimpleLight>() && !applicationLight.UncheckedGet<GlfSimpleLight>().IsDomeLight();
        data.color = value(get("color"), data.color);
        data.intensity = value(get("intensity"), 1.f) * std::exp2(value(get("exposure"), 0.f));
        if(value(get("enableColorTemperature"),false)) {
            const auto temperature=UsdLuxBlackbodyTemperatureAsRgb(value(get("colorTemperature"),6500.f));
            for(int c=0;c<3;++c) data.color[c]*=temperature[c];
        }
        if(value(get("normalize"),false)) data.flags|=HDUE_LIGHT_NORMALIZE;
        if(!value(get("shadow:enable"),true)) data.flags&=~HDUE_LIGHT_SHADOWS;
        if(value(get("treatAsPoint"),false)) data.flags|=HDUE_LIGHT_POINT;
        // Hydra strips "inputs:" from the UsdLux schema inputs only, so accept both spellings.
        if(!value(get("hdue:visibleBackground"),true) || !value(get("inputs:hdue:visibleBackground"),true)) data.flags&=~HDUE_LIGHT_BACKGROUND;
        data.diffuse=value(get("diffuse"),1.f); data.specular=value(get("specular"),1.f);
        data.angle=value(get("angle"),.53f);
        data.coneAngle=value(get("shaping:cone:angle"),180.f); data.coneSoftness=value(get("shaping:cone:softness"),0.f);
        auto texture=get("texture:file");
        if(applicationLight.IsHolding<GlfSimpleLight>() && applicationLight.UncheckedGet<GlfSimpleLight>().IsDomeLight())
            texture=VtValue(applicationLight.UncheckedGet<GlfSimpleLight>().GetDomeLightTextureFile());
        if(texture.IsHolding<SdfAssetPath>()) {
            const auto& file=texture.UncheckedGet<SdfAssetPath>();
            data.texture=file.GetResolvedPath().empty()?file.GetAssetPath():file.GetResolvedPath();
        }
        const auto format=value(get("texture:format"),TfToken("automatic"));
        data.textureFormat=format==TfToken("automatic")?HDUE_ENVIRONMENT_AUTOMATIC:format==TfToken("latlong")?HDUE_ENVIRONMENT_LATLONG:99;
        if (data.viewer) {
            // Hdx uses 15000 for its camera light when the renderer is not
            // Storm. Treat this application light separately from USD lights.
            const auto diffuse = applicationLight.UncheckedGet<GlfSimpleLight>().GetDiffuse();
            data.color = GfVec3f(diffuse[0], diffuse[1], diffuse[2]);
            data.intensity = 1;
            data.transform = GfMatrix4d(1);
            data.type = HDUE_CAMERA_DISTANT_LIGHT;
        }
        const bool radial=type_==HDUE_SPHERE_LIGHT || type_==HDUE_DISK_LIGHT || type_==HDUE_CYLINDER_LIGHT;
        data.width=value(get(radial?"radius":"width"),radial?.5f:1.f);
        data.height=type_==HDUE_DISK_LIGHT?data.width:value(get("height"),1.f);
        data.length=value(get("length"),1.f);
        auto* state = static_cast<HdUEState*>(param);
        std::lock_guard lock(state->mutex);
        const auto old = state->lights.find(data.id);
        if(old!=state->lights.end() && old->second.transform==data.transform && old->second.texture==data.texture &&
            old->second.color==data.color && old->second.intensity==data.intensity && old->second.visible==data.visible &&
            old->second.type==data.type && old->second.width==data.width && old->second.height==data.height && old->second.length==data.length &&
            old->second.flags==data.flags && old->second.diffuse==data.diffuse && old->second.specular==data.specular &&
            old->second.angle==data.angle && old->second.coneAngle==data.coneAngle && old->second.coneSoftness==data.coneSoftness &&
            old->second.textureFormat==data.textureFormat) {*bits=Clean; return;}
        if (data.viewer && old != state->lights.end() && old->second.viewer && old->second.color == data.color && old->second.visible == data.visible) {
            // The backend follows the render camera at request time. Moving
            // Hdx's camera light must not submit/cancel the entire scene.
            *bits = Clean;
            return;
        }
        state->lights[data.id] = data; state->dirtyLights.insert(data.id); ++state->revision;
        *bits = Clean;
    }
    void Finalize(HdRenderParam* param) override { static_cast<HdUEState*>(param)->erase(GetId().GetString()); }
};
}
HdRprim* HdUECreateMesh(const SdfPath& id) { return new Mesh(id); }
void HdUERefreshWetMasks(HdUEState& state, HdRenderIndex* index) {
    std::set<SdfPath> sources;
    { std::lock_guard lock(state.mutex);
      for (const auto& [id,part]:state.meshes) {
        const auto name=HdUEWetValue<std::string>(HdUEWetSettings(*state.wetBindings,part),"maskPrimvar","");
        if (!name.empty() && !part.masks.count(name) && !part.maskErrors.count(name)) sources.insert(SdfPath(part.sourceId));
      }
    }
    for (const auto& id:sources)
        if (const auto* mesh=dynamic_cast<const Mesh*>(index->GetRprim(id)))
            if (auto* delegate=index->GetSceneDelegateForRprim(id)) mesh->RefreshSelectedMasks(delegate,state);
}
HdSprim* HdUECreateMaterial(const SdfPath& id) { return new Material(id); }
HdSprim* HdUECreateLight(const SdfPath& id, uint32_t type) { return new Light(id, type); }
PXR_NAMESPACE_CLOSE_SCOPE
