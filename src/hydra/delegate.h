#pragma once
#include "hdue/backend.hpp"
#include "picking.h"
#include "preview_material.h"
#include "pxr/pxr.h"
#include "pxr/imaging/hd/renderDelegate.h"
#include "pxr/imaging/hd/renderBuffer.h"
#include "pxr/base/gf/matrix4d.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec4f.h"
#include <chrono>
#include <map>
#include <set>
#include <mutex>
#include <vector>

#ifdef HDUE_HYDRA_EXPORTS
#define HDUE_HYDRA_API __declspec(dllexport)
#else
#define HDUE_HYDRA_API __declspec(dllimport)
#endif

PXR_NAMESPACE_OPEN_SCOPE
struct HdUEMeshData {
    std::string id, material, scenePath, sceneAsset, bindingPath, sourceId;
    std::vector<GfVec3f> points, normals;
    std::vector<GfVec2f> uv;
    // Linear color and opacity per corner, when the material reads them.
    std::vector<GfVec4f> colors;
    std::vector<HdUENote> notes;
    std::map<std::string, std::vector<float>> masks;
    std::map<std::string, std::string> maskErrors;
    std::vector<uint32_t> sourceCorners;
    GfMatrix4d transform{1};
    bool visible = true, doubleSided = false;
    // Built by the first pick; most renders never need it.
    mutable std::shared_ptr<const HdUEPickMesh> pickMesh;
    const HdUEPickMesh& picking() const { if (!pickMesh) pickMesh = std::make_shared<HdUEPickMesh>(points); return *pickMesh; }
    // Points, normals, UVs or subsets differ from the uploaded version.
    bool geometryDirty = true;
    // The points have changed since the prim appeared.
    bool deforming = false;
    // World transform of every instance, including the prototype transform.
    bool instanced = false;
    std::vector<GfMatrix4d> instances;
    std::vector<GfVec3f> instanceColors;
};
struct HdUELightData {
    std::string id;
    std::string texture;
    GfMatrix4d transform{1};
    GfVec3f color{1};
    uint32_t type = HDUE_DISTANT_LIGHT;
    float intensity = 1, width = 1, height = 1, length = 1, angle = .53f;
    float diffuse=1, specular=1, coneAngle=180, coneSoftness=0;
    uint32_t flags=HDUE_LIGHT_SHADOWS|HDUE_LIGHT_BACKGROUND|HDUE_LIGHT_MEGALIGHTS,textureFormat=HDUE_ENVIRONMENT_AUTOMATIC;
    bool visible = true, viewer = false;
};
// Wall-clock milliseconds of the latest scene submission and render, by stage.
struct HdUETimings {
    double sync = 0, convert = 0, apply = 0, wait = 0;
};
struct HdUEState : HdRenderParam {
    using Clock = std::chrono::steady_clock;
    HdUETimings timings;
    Clock::time_point pictureStart{};   // First request of the picture, before settling and light groups.
    double pictureScene = 0, pictureTime = 0;   // Milliseconds: scene update, whole picture.
    Clock::time_point syncStart{}, submitEnd{};
    static double milliseconds(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
    void syncing() { std::lock_guard lock(mutex); if (syncStart == Clock::time_point{}) syncStart = Clock::now(); }
    std::mutex mutex;
    std::map<std::string, HdUEMeshData> meshes;
    std::map<std::string, HdUEMaterialData> materials;
    std::map<std::string, HdUELightData> lights;
    std::map<std::string, uint64_t> geometryRevisions;
    // What the backend holds for a mesh: upload path and baked transform.
    struct Uploaded { uint32_t path = 0; bool baked = false; GfMatrix4d transform{1}; };
    std::map<std::string, Uploaded> uploaded;
    HdRenderIndex* renderIndex = nullptr;
    // Findings that belong to neither a mesh nor a material, by prim path.
    std::map<std::string, std::vector<HdUENote>> notes;
    mutable std::string diagnostics; mutable uint64_t diagnosticsRevision = 0;
    std::set<std::string> dirtyMeshes, dirtyMaterials, dirtyLights, removed;
    HdRenderSettingsMap settings;
    std::shared_ptr<const VtDictionary> wetBindings = std::make_shared<const VtDictionary>();
    std::shared_ptr<hdue::Backend> backend;
    HdueSession session = 0;
    uint32_t width = 0, height = 0;
    uint64_t revision = 1, submittedRevision = 0, generation = 0;
    uint64_t requestSettingsRevision = 1;
    uint64_t submittedRequestSettingsRevision = 0;
    uint64_t publishedFrames = 0, sceneSubmissions = 0, coalescedCameraUpdates = 0;
    uint64_t staleFrameRetries = 0;
    uint64_t submittedMeshes = 0, submittedMaterials = 0, materialParameterUpdates = 0;
    uint64_t gpuLocalMemoryBytes = 0;
    bool gpuMemoryAvailable = false;
    int viewerLights = 0;
    bool autoLightActive = false;
    double requestCpuMsTotal = 0;
    std::string error;
    HdueFrameInfo lastFrame{};
    HdueRendererInfo rendererInfo{sizeof(HdueRendererInfo)};
    uint32_t createThread = 0, executeThread = 0;
    VtDictionary pickResult;
    std::map<std::string, uint32_t> pickMaterialFlags;
    bool firstBatch = true;
    bool assetRequestPending = false;
    HdueAssetSceneStatus nativeAssets{sizeof(HdueAssetSceneStatus)};
    HdueSurfaceStatus surfaceStatus{sizeof(HdueSurfaceStatus)};
    uint32_t submittedNativeLights = 0;
    ~HdUEState() override;
    void erase(const std::string& id);
    template<class T> T setting(const char* key, T fallback) const {
        const auto it = settings.find(TfToken(key));
        return it != settings.end() && it->second.IsHolding<T>() ? it->second.UncheckedGet<T>() : fallback;
    }
    // The lights of the group being rendered; everything while it is off.
    bool lightFilterActive = false; std::vector<std::string> lightFilter;
    bool lit(const std::string& id) const;
    // Textures as the backend was last told to load them.
    int textureResolution = -1; bool textureMipmaps = true;
    HdueTextureStatus textureStatus{sizeof(HdueTextureStatus)};
    GfVec3d convert(const GfVec3d& point, bool direction = false) const;
};

std::string HdUEDiagnosticsJson(const HdUEState& state);

class HDUE_HYDRA_API HdUERenderBuffer final : public HdRenderBuffer {
public:
    explicit HdUERenderBuffer(const SdfPath& id);
    bool Allocate(const GfVec3i&, HdFormat, bool) override;
    unsigned int GetWidth() const override;
    unsigned int GetHeight() const override;
    unsigned int GetDepth() const override { return 1; }
    HdFormat GetFormat() const override { std::lock_guard lock(mutex_); return format_; }
    bool IsMultiSampled() const override { std::lock_guard lock(mutex_); return multiSampled_; }
    void* Map() override;
    void Unmap() override;
    bool IsMapped() const override;
    void Resolve() override {}
    bool IsConverged() const override;
    void publish(const HdueFrameInfo&, std::vector<float> pixels);
    void invalidate();
    std::string allocationError() const { std::lock_guard lock(mutex_); return allocationError_; }
protected:
    void _Deallocate() override;
private:
    mutable std::mutex mutex_;
    uint32_t width_ = 0, height_ = 0, maps_ = 0;
    HdFormat format_ = HdFormatFloat32Vec4;
    bool converged_ = false, multiSampled_ = false;
    std::string allocationError_;
    std::shared_ptr<std::vector<float>> pixels_, pinned_;
};

class HDUE_HYDRA_API HdUERenderDelegate final : public HdRenderDelegate {
public:
    explicit HdUERenderDelegate(const HdRenderSettingsMap& settings);
    ~HdUERenderDelegate() override;
    const TfTokenVector& GetSupportedRprimTypes() const override;
    const TfTokenVector& GetSupportedSprimTypes() const override;
    const TfTokenVector& GetSupportedBprimTypes() const override;
    HdRenderParam* GetRenderParam() const override { return state_.get(); }
    HdResourceRegistrySharedPtr GetResourceRegistry() const override { return registry_; }
    HdRenderPassSharedPtr CreateRenderPass(HdRenderIndex*, const HdRprimCollection&) override;
    HdInstancer* CreateInstancer(HdSceneDelegate*, const SdfPath&) override;
    void DestroyInstancer(HdInstancer*) override;
    HdRprim* CreateRprim(const TfToken&, const SdfPath&) override;
    void DestroyRprim(HdRprim*) override;
    HdSprim* CreateSprim(const TfToken&, const SdfPath&) override;
    HdSprim* CreateFallbackSprim(const TfToken&) override;
    void DestroySprim(HdSprim*) override;
    HdBprim* CreateBprim(const TfToken&, const SdfPath&) override;
    HdBprim* CreateFallbackBprim(const TfToken&) override;
    void DestroyBprim(HdBprim*) override;
    void CommitResources(HdChangeTracker*) override {}
    TfTokenVector GetMaterialRenderContexts() const override;
    HdAovDescriptor GetDefaultAovDescriptor(const TfToken&) const override;
    HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override;
    void SetRenderSetting(const TfToken&, const VtValue&) override;
    VtDictionary GetRenderStats() const override;
    bool InvokeCommand(const TfToken&, const HdCommandArgs&) override;
private:
    std::shared_ptr<HdUEState> state_;
    HdResourceRegistrySharedPtr registry_;
};
PXR_NAMESPACE_CLOSE_SCOPE

