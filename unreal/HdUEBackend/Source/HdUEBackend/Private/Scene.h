#pragma once
#include "CoreMinimal.h"
#include "hdue/bridge.h"
#include "hdue/material_api.h"
#include "hdue/surface_api.h"
#include "hdue/emission_api.h"
#include "hdue/geometry_api.h"
#include "hdue/preview_api.h"
#include "RenderCommandFence.h"
#include "UObject/StrongObjectPtr.h"
#include "NativeAssets.h"
class UWorld;
class AActor;
class UMaterialInterface;
class UTexture2D;
class UStaticMesh;
class UMaterialInstanceDynamic;
struct FNativePickGeometry;
class FHdueLighting;

class FHdueScene {
public:
    explicit FHdueScene(UWorld* InWorld);
    ~FHdueScene();
    bool Apply(const HdueSceneBatch& Batch, FString& Error);
    void UpdateCameraLights(const FVector& Eye, const FVector& Target, const FVector& Up);
    HdueResult SetMaterialParameters(const HdueMaterialUpdate& Update, FString& Error);
    HdueResult GetMaterialStats(const char* Id, HdueMaterialStats& Stats, FString& Error);
    HdueResult ApplyEmission(const HdueEmissionBatch& Batch, FString& Error);
    HdueResult ApplySurface(const HdueSurfaceBatch& Batch, FString& Error);
    HdueSurfaceStatus SurfaceStatus() const;
    HdueResult DescribeGeometry(const HdueGeometryBatch& Batch, FString& Error);
    HdueGeometryStatus GeometryStatus() const;
    HdueResult DescribeMaterials(const HduePreviewBatch& Batch, FString& Error);
    bool SurfaceReady() const;
    TArray<TStrongObjectPtr<UTexture2D>> GatherVirtualTextures() const;
    bool HasRefractiveMaterials() const;
    HdueResult PickNative(const HdueNativeRay& Ray, HdueNativeHit& Hit, FString& ObjectId, FString& Error);
    FHdueNativeAssets Assets;
    TUniquePtr<FHdueLighting> Lighting;
private:
    UWorld* World;
    TMap<FString, AActor*> Actors;
    TMap<FString, FVector> CameraLightDirections;
    TMap<FString, FString> MeshMaterials;
    TMap<FString, TStrongObjectPtr<UMaterialInterface>> Materials;
    // Culling is fixed when a material is cooked. Generic materials therefore
    // keep a second instance with the same parameters for double-sided meshes.
    TMap<FString, TStrongObjectPtr<UMaterialInstanceDynamic>> DoubleSidedMaterials;
    TSet<FString> DoubleSidedMeshes;
    struct FWet {
        FString Asset;
        UMaterialInterface* Base = nullptr;
        TStrongObjectPtr<UMaterialInstanceDynamic> Material;
        TArray<float> Mask;
        uint64 Revision = 0;
    };
    TMap<FString, TSharedPtr<FWet>> WetBindings;
    TMap<FString, uint64> GeometryRevisions;
    // Descriptions wait here for the next Apply.
    struct FGeometry {
        uint32 Flags = 0;
        // Owned by the caller until Apply returns.
        const float* ColorSource = nullptr;
        TArray<float> InstanceColors;
        TArray<FMatrix> Instances;
        bool Instanced = false;
    };
    TMap<FString, FGeometry> PendingGeometry;
    struct FPreview {
        const TCHAR* Parent = nullptr;
        TArray<TPair<FName, float>> Scalars;
        TArray<TPair<FName, FLinearColor>> Vectors;
        TArray<TPair<FName, TStrongObjectPtr<UTexture2D>>> Textures;
    };
    TMap<FString, FPreview> PendingMaterials;
    TMap<FString, uint64> StaticBytes;
    TMap<FString, TStrongObjectPtr<UStaticMesh>> MirroredMeshes;
    void SetInstances(AActor* Actor, const FGeometry& Geometry, const TFunctionRef<UStaticMesh*()>& Mirror);
    FRenderCommandFence SurfaceFence;
    uint64 MaskUploads = 0, MaskBytes = 0, GeometryUploads = 0, SurfaceUpdates = 0;
    TMap<FString, TSharedPtr<FNativePickGeometry>> NativePickGeometry;
    void Remove(const FString& Id);
    void BindMaterials();
    void SyncDoubleSided(const FString& MaterialId);
};
