#include "Scene.h"
#include "Lighting.h"
#include "Components/DynamicMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "ImageUtils.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/Material.h"
#include "MaterialShared.h"
#include "RHI.h"
#include "StaticGeometry.h"
#include "Textures.h"
#include "Async/ParallelFor.h"
#include "Components/InstancedStaticMeshComponent.h"

FHdueScene::FHdueScene(UWorld* InWorld) : Assets(InWorld), Lighting(MakeUnique<FHdueLighting>(InWorld)), World(InWorld) {}
FHdueScene::~FHdueScene() {
    for (auto& Entry : Actors) if (IsValid(Entry.Value)) World->DestroyActor(Entry.Value);
}
bool FHdueScene::HasRefractiveMaterials() const {
    for (const auto& Entry : Materials) {
        const auto* Base = Entry.Value->GetMaterial();
        if (Base && Base->BlendMode == BLEND_TranslucentColoredTransmittance &&
            (Base->RefractionMethod == RM_IndexOfRefraction || Base->RefractionMethod == RM_IndexOfRefractionFromF0)) return true;
    }
    for (auto* Actor : Assets.GetActors()) {
        TArray<UMeshComponent*> Meshes; Actor->GetComponents(Meshes);
        for (const auto* Mesh : Meshes) for (int32 I=0; I<Mesh->GetNumMaterials(); ++I) {
            const auto* Material=Mesh->GetMaterial(I); const auto* Base=Material?Material->GetMaterial():nullptr;
            if (Base && Base->BlendMode==BLEND_TranslucentColoredTransmittance &&
                (Base->RefractionMethod==RM_IndexOfRefraction || Base->RefractionMethod==RM_IndexOfRefractionFromF0)) return true;
        }
    }
    return false;
}
TArray<TStrongObjectPtr<UTexture2D>> FHdueScene::GatherVirtualTextures() const {
    TSet<UTexture2D*> Unique;
    TArray<TStrongObjectPtr<UTexture2D>> Result;
    TArray<AActor*> All = Assets.GetActors();
    for (const auto& Entry : Actors) All.Add(Entry.Value);
    for (auto* Actor : All) {
        if (!IsValid(Actor) || Actor->IsHidden()) continue;
        TArray<UMeshComponent*> Meshes; Actor->GetComponents(Meshes);
        for (const auto* Mesh : Meshes) {
        if (!Mesh->IsVisible()) continue;
        for (int32 Index = 0; Index < Mesh->GetNumMaterials(); ++Index) {
            const auto* Material = Mesh->GetMaterial(Index);
            if (!Material) continue;
            TArray<UTexture*> Textures;
            Material->GetUsedTextures(Textures);
            for (UTexture* Texture : Textures) {
                auto* Texture2D = Cast<UTexture2D>(Texture);
                if (Texture2D && Texture2D->VirtualTextureStreaming && !Unique.Contains(Texture2D)) {
                    Unique.Add(Texture2D);
                    Result.Emplace(Texture2D);
                }
            }
        }
        }
    }
    return Result;
}
void FHdueScene::Remove(const FString& Id) {
    Lighting->Remove(Id);
    CameraLightDirections.Remove(Id);
    if (AActor** Actor = Actors.Find(Id)) {
        if (IsValid(*Actor)) World->DestroyActor(*Actor);
        Actors.Remove(Id);
    }
    Materials.Remove(Id);
    DoubleSidedMaterials.Remove(Id);
    MeshMaterials.Remove(Id);
    DoubleSidedMeshes.Remove(Id);
    WetBindings.Remove(Id);
    GeometryRevisions.Remove(Id);
    StaticBytes.Remove(Id); MirroredMeshes.Remove(Id);
}
void FHdueScene::SyncDoubleSided(const FString& MaterialId) {
    const auto* Source = Materials.Find(MaterialId);
    const auto* Twin = DoubleSidedMaterials.Find(MaterialId);
    if (Source && Twin) (*Twin)->CopyParameterOverrides(Cast<UMaterialInstanceDynamic>(Source->Get()));
}
void FHdueScene::BindMaterials() {
    for (const auto& Entry : MeshMaterials) {
        AActor** Actor = Actors.Find(Entry.Key);
        if (!Actor || !IsValid(*Actor)) continue;
        TArray<UMeshComponent*> Components; (*Actor)->GetComponents(Components);
        if (const auto* Material = Materials.Find(Entry.Value)) {
            UMaterialInterface* Desired=Material->Get();
            const auto* Twin = DoubleSidedMeshes.Contains(Entry.Key) ? DoubleSidedMaterials.Find(Entry.Value) : nullptr;
            if (Twin) Desired=Twin->Get();
            if (const auto* Wet = WetBindings.Find(Entry.Key); Wet && (*Wet)->Base == Material->Get() &&
                (*Wet)->Revision == GeometryRevisions.FindRef(Entry.Key)) Desired=(*Wet)->Material.Get();
            for (auto* Component : Components) if (Component->GetMaterial(0)!=Desired) Component->SetMaterial(0,Desired);
        }
    }
}
HdueResult FHdueScene::DescribeGeometry(const HdueGeometryBatch& Batch, FString& Error) {
    if (Batch.struct_size != sizeof(Batch) || (Batch.geometry_count && !Batch.geometries)) {
        Error = TEXT("Invalid geometry batch."); return HDUE_INVALID_ARGUMENT;
    }
    for (uint32 I = 0; I < Batch.geometry_count; ++I) {
        const auto& D = Batch.geometries[I];
        if (D.struct_size != sizeof(D) || D.reserved || !D.id || D.instance_count > 20000000 ||
            (D.flags & ~(HDUE_GEOMETRY_DYNAMIC | HDUE_GEOMETRY_KEEP)) || (D.instance_count && !D.instances) ||
            (D.instances && (D.flags & HDUE_GEOMETRY_DYNAMIC))) {
            Error = TEXT("Invalid geometry description."); return HDUE_INVALID_ARGUMENT;
        }
    }
    for (uint32 I = 0; I < Batch.geometry_count; ++I) {
        const auto& D = Batch.geometries[I];
        FGeometry Item; Item.Flags = D.flags; Item.Instanced = D.instances != nullptr;
        Item.ColorSource = D.colors;
        Item.Instances.SetNumUninitialized(D.instance_count);
        for (uint32 N = 0; N < D.instance_count; ++N) for (int32 C = 0; C < 16; ++C) Item.Instances[N].M[C/4][C%4] = D.instances[N*16+C];
        if (D.instance_colors) Item.InstanceColors.Append(D.instance_colors, D.instance_count * 3);
        PendingGeometry.Add(UTF8_TO_TCHAR(D.id), MoveTemp(Item));
    }
    return HDUE_OK;
}
HdueGeometryStatus FHdueScene::GeometryStatus() const {
    HdueGeometryStatus Status{sizeof(HdueGeometryStatus)};
    for (const auto& Entry : Actors) {
        if (!IsValid(Entry.Value)) continue;
        if (Entry.Value->FindComponentByClass<UDynamicMeshComponent>()) ++Status.dynamic_meshes;
        TArray<UStaticMeshComponent*> Components; Entry.Value->GetComponents(Components);
        if (!Components.IsEmpty()) ++Status.static_meshes;
        for (const auto* Component : Components)
            if (const auto* Instanced = Cast<UInstancedStaticMeshComponent>(Component)) Status.instances += Instanced->GetInstanceCount();
    }
    for (const auto& Entry : StaticBytes) Status.geometry_bytes += Entry.Value;
    return Status;
}
void FHdueScene::SetInstances(AActor* Actor, const FGeometry& Geometry, const TFunctionRef<UStaticMesh*()>& Mirror) {
    // UE renders a mirrored instance with the winding of its component. Draw
    // the mirrored ones from a mirrored copy of the geometry instead.
    const FMatrix Flip = FScaleMatrix(FVector(-1, 1, 1));
    TArray<UInstancedStaticMeshComponent*> Components; Actor->GetComponents(Components);
    for (int32 Side = 0; Side < 2; ++Side) {
        TArray<FTransform> Transforms; TArray<float> Colors;
        for (int32 I = 0; I < Geometry.Instances.Num(); ++I) {
            const FMatrix& Matrix = Geometry.Instances[I];
            const double Determinant = Matrix.RotDeterminant();
            if (Determinant == 0 || (Determinant < 0) != (Side == 1)) continue;
            Transforms.Emplace(Side ? Flip * Matrix : Matrix);
            if (!Geometry.InstanceColors.IsEmpty()) Colors.Append(&Geometry.InstanceColors[I*3], 3);
        }
        auto* Component = Components.IsValidIndex(Side) ? Components[Side] : nullptr;
        if (!Component) {
            if (Side && Transforms.IsEmpty()) continue;
            Component = NewObject<UInstancedStaticMeshComponent>(Actor);
            Component->SetMobility(EComponentMobility::Movable);
            Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Component->bDisableCollision = true;
            Component->SetupAttachment(Actor->GetRootComponent());
            Actor->AddInstanceComponent(Component);
            Component->RegisterComponent();
        }
        if (Side && !Transforms.IsEmpty()) Component->SetStaticMesh(Mirror());
        Component->ClearInstances();
        Component->SetNumCustomDataFloats(Colors.IsEmpty() ? 0 : 3);
        if (Transforms.IsEmpty()) continue;
        Component->PreAllocateInstancesMemory(Transforms.Num());
        Component->AddInstances(Transforms, false, false, false);
        if (!Colors.IsEmpty()) Component->SetCustomData(0, Transforms.Num() - 1, Colors, true);
    }
}
bool FHdueScene::Apply(const HdueSceneBatch& Batch, FString& Error) {
    if ((Batch.material_count && !Batch.materials) || (Batch.mesh_count && !Batch.meshes) ||
        (Batch.light_count && !Batch.lights) || (Batch.removed_count && !Batch.removed_ids)) {
        Error = TEXT("Missing scene batch data."); return false;
    }
    const auto Descriptions = MoveTemp(PendingGeometry); PendingGeometry.Reset();
    const auto Previews = MoveTemp(PendingMaterials); PendingMaterials.Reset();
    // Validate all mesh array bounds before mutating the scene.
    for (uint32 Index = 0; Index < Batch.mesh_count; ++Index) {
        const auto& Mesh = Batch.meshes[Index];
        if (!Mesh.id || Mesh.index_count % 3 || Mesh.vertex_count > 10000000 ||
            (Mesh.vertex_count && !Mesh.positions) || (Mesh.index_count && !Mesh.indices)) {
            Error = TEXT("Invalid mesh descriptor."); return false;
        }
        for (uint32 I = 0; I < Mesh.index_count; ++I) {
            if (Mesh.indices[I] >= Mesh.vertex_count) { Error = TEXT("Mesh index out of range."); return false; }
        }
    }
    if (Batch.reset_scene) {
        Lighting->Clear();
        Assets.Reset();
        for (const auto& Entry : Actors) if (IsValid(Entry.Value)) World->DestroyActor(Entry.Value);
        // Preserve the native host's bootstrap map until an explicit reset.
        // Never sweep another streamed Level's actors during a scene update.
        TArray<AActor*> Fixtures;
        for (TActorIterator<AActor> It(World); It; ++It)
            if (It->GetLevel()==World->PersistentLevel && (It->FindComponentByClass<UMeshComponent>() || It->FindComponentByClass<ULightComponent>())) Fixtures.Add(*It);
        for (auto* A : Fixtures) World->DestroyActor(A);
        Actors.Empty(); CameraLightDirections.Empty(); MeshMaterials.Empty(); Materials.Empty();
        DoubleSidedMaterials.Empty(); DoubleSidedMeshes.Empty();
        WetBindings.Empty(); GeometryRevisions.Empty(); StaticBytes.Empty(); MirroredMeshes.Empty();
    }
    for (uint32 Index = 0; Index < Batch.removed_count; ++Index) {
        if (Batch.removed_ids[Index]) Remove(UTF8_TO_TCHAR(Batch.removed_ids[Index]));
    }
    TArray<FHdueTextureRequest> TextureRequests; TextureRequests.Reserve(Batch.material_count);
    TArray<int32> BaseTextures; BaseTextures.Init(INDEX_NONE, Batch.material_count);
    for (uint32 Index = 0; Index < Batch.material_count; ++Index) {
        const auto& Desc = Batch.materials[Index];
        if (Desc.base_color_texture && *Desc.base_color_texture && !(Desc.native_asset && *Desc.native_asset))
            BaseTextures[Index] = TextureRequests.Add({UTF8_TO_TCHAR(Desc.base_color_texture)});
    }
    const auto LoadedTextures = HdUELoadTextures(TextureRequests);
    // Parameter edits keep the instance, and with it the mesh bindings.
    const auto Instantiate = [&](const auto* Entry, UMaterialInterface* Parent) {
        auto* Existing = Entry ? Cast<UMaterialInstanceDynamic>(Entry->Get()) : nullptr;
        if (Existing && Existing->Parent == Parent) { Existing->ClearParameterValues(); return Existing; }
        return UMaterialInstanceDynamic::Create(Parent, World);
    };
    for (uint32 Index = 0; Index < Batch.material_count; ++Index) {
        const auto& Desc = Batch.materials[Index];
        if (!Desc.id) { Error = TEXT("Material has no ID."); return false; }
        UMaterialInterface* Material = nullptr;
        UMaterialInstanceDynamic* DoubleSided = nullptr;
        if (Desc.native_asset && *Desc.native_asset) {
            Material = LoadObject<UMaterialInterface>(nullptr, UTF8_TO_TCHAR(Desc.native_asset));
            if (Material) {
                const auto* Entry=Materials.Find(UTF8_TO_TCHAR(Desc.id));
                auto* Existing=Entry?Cast<UMaterialInstanceDynamic>(Entry->Get()):nullptr;
                if (Existing && Existing->Parent==Material) { Existing->ClearParameterValues(); Material=Existing; }
                else Material=UMaterialInstanceDynamic::Create(Material,World);
            }
        } else if (const auto* Preview = Previews.Find(UTF8_TO_TCHAR(Desc.id))) {
            const FString Name = Preview->Parent, Twin = Name + TEXT("DoubleSided");
            auto* Parent = LoadObject<UMaterialInterface>(nullptr, *(TEXT("/Game/HdUE/") + Name + TEXT(".") + Name));
            auto* TwinParent = LoadObject<UMaterialInterface>(nullptr, *(TEXT("/Game/HdUE/") + Twin + TEXT(".") + Twin));
            if (!Parent || !TwinParent) { Error = TEXT("Preview material asset missing. Prepare/cook current content."); return false; }
            auto* Instance = Instantiate(Materials.Find(UTF8_TO_TCHAR(Desc.id)), Parent);
            for (const auto& P : Preview->Scalars) Instance->SetScalarParameterValue(P.Key, P.Value);
            for (const auto& P : Preview->Vectors) Instance->SetVectorParameterValue(P.Key, P.Value);
            for (const auto& P : Preview->Textures) Instance->SetTextureParameterValue(P.Key, P.Value.Get());
            Material = Instance;
            DoubleSided = Instantiate(DoubleSidedMaterials.Find(UTF8_TO_TCHAR(Desc.id)), TwinParent);
        } else {
            if (!FMath::IsFinite(Desc.base_color[3])) { Error = TEXT("Material opacity must be finite."); return false; }
            const float Opacity = FMath::Clamp(Desc.base_color[3], 0.f, 1.f);
            const TCHAR* ParentPath = Opacity < 1.f
                ? TEXT("/Game/HdUE/M_PreviewSurfaceTranslucent.M_PreviewSurfaceTranslucent")
                : TEXT("/Game/HdUE/M_PreviewSurface.M_PreviewSurface");
            auto* Parent = LoadObject<UMaterialInterface>(nullptr, ParentPath);
            if (Parent) {
                auto* Instance = Instantiate(Materials.Find(UTF8_TO_TCHAR(Desc.id)), Parent);
                Instance->SetVectorParameterValue(TEXT("BaseColor"), FLinearColor(Desc.base_color[0], Desc.base_color[1], Desc.base_color[2], Desc.base_color[3]));
                Instance->SetScalarParameterValue(TEXT("Metallic"), FMath::Clamp(Desc.metallic, 0.f, 1.f));
                Instance->SetScalarParameterValue(TEXT("Roughness"), FMath::Clamp(Desc.roughness, 0.f, 1.f));
                if (Opacity < 1.f) Instance->SetScalarParameterValue(TEXT("Opacity"), Opacity);
                // A file that cannot be read is reported in the texture status
                // and leaves the constant color; it must not stop the scene.
                if (BaseTextures[Index] != INDEX_NONE)
                    if (auto* Texture = LoadedTextures[BaseTextures[Index]].Get()) Instance->SetTextureParameterValue(TEXT("BaseColorTexture"), Texture);
                Material = Instance;
                const TCHAR* TwinPath = Opacity < 1.f
                    ? TEXT("/Game/HdUE/M_PreviewSurfaceTranslucentDoubleSided.M_PreviewSurfaceTranslucentDoubleSided")
                    : TEXT("/Game/HdUE/M_PreviewSurfaceDoubleSided.M_PreviewSurfaceDoubleSided");
                auto* TwinParent = LoadObject<UMaterialInterface>(nullptr, TwinPath);
                if (!TwinParent) { Error = TEXT("Double-sided material asset missing. Prepare/cook current content."); return false; }
                DoubleSided = Instantiate(DoubleSidedMaterials.Find(UTF8_TO_TCHAR(Desc.id)), TwinParent);
            }
        }
        if (!Material) { Error = TEXT("Material asset missing. Prepare/cook content or check the native asset path."); return false; }
        const FString MaterialId = UTF8_TO_TCHAR(Desc.id);
        Materials.Add(MaterialId, TStrongObjectPtr<UMaterialInterface>(Material));
        if (DoubleSided) {
            DoubleSidedMaterials.Add(MaterialId, TStrongObjectPtr<UMaterialInstanceDynamic>(DoubleSided));
            SyncDoubleSided(MaterialId);
        } else DoubleSidedMaterials.Remove(MaterialId);
    }
    // Welding dominates the upload of static meshes. Prepare a bounded number
    // of them in parallel, then create the engine objects on this thread.
    constexpr uint32 Window = 64;
    TArray<FHdueStaticGeometry> Welded;
    const auto Source = [&](const HdueMeshDesc& Desc, const FGeometry& Geometry) {
        FHdueStaticSource Result; Result.Positions = Desc.positions; Result.Normals = Desc.normals; Result.UV = Desc.uv;
        Result.Colors = Geometry.ColorSource;
        Result.Indices = Desc.indices; Result.VertexCount = Desc.vertex_count; Result.IndexCount = Desc.index_count;
        return Result;
    };
    const auto Describe = [&](const HdueMeshDesc& Desc) { return Descriptions.Find(UTF8_TO_TCHAR(Desc.id)); };
    const auto Uploads = [](const HdueMeshDesc& Desc, const FGeometry* Geometry) {
        return Geometry && !(Geometry->Flags & (HDUE_GEOMETRY_DYNAMIC | HDUE_GEOMETRY_KEEP)) && !(Desc.native_asset && *Desc.native_asset);
    };
    for (uint32 Index = 0; Index < Batch.mesh_count; ++Index) {
        if (Index % Window == 0) {
            const int32 Count = FMath::Min(Window, Batch.mesh_count - Index);
            Welded.Reset(); Welded.SetNum(Count);
            ParallelFor(Count, [&](int32 I) {
                const auto& Item = Batch.meshes[Index + I]; const auto* Geometry = Describe(Item);
                if (Uploads(Item, Geometry)) HdUEWeldGeometry(Source(Item, *Geometry), Welded[I]);
            }, EParallelForFlags::Unbalanced);
        }
        const auto& Desc = Batch.meshes[Index];
        const FString Id = UTF8_TO_TCHAR(Desc.id);
        const FGeometry* Geometry = Descriptions.Find(Id);
        const bool Keep = Geometry && (Geometry->Flags & HDUE_GEOMETRY_KEEP);
        const bool Instanced = Geometry && Geometry->Instanced;
        AActor* Actor = Actors.FindRef(Id);
        const bool Native = Desc.native_asset && *Desc.native_asset;
        const bool Static = Native || (Geometry && !(Geometry->Flags & HDUE_GEOMETRY_DYNAMIC));
        const auto* Current = Actor ? Actor->FindComponentByClass<UStaticMeshComponent>() : nullptr;
        if (Keep) {
            if (!Actor || (Current && Current->IsA<UInstancedStaticMeshComponent>()) != Instanced) {
                Error = TEXT("No uploaded geometry to keep: ") + Id; return false;
            }
        } else if (Actor && ((Current != nullptr) != Static || (Current && Current->IsA<UInstancedStaticMeshComponent>()) != Instanced)) {
            Remove(Id); Actor = nullptr;
        }
        if (!Actor) {
            Actor = World->SpawnActor<AActor>();
            Actors.Add(Id, Actor);
            if (Static) {
                auto* Component = Instanced ? NewObject<UInstancedStaticMeshComponent>(Actor) : NewObject<UStaticMeshComponent>(Actor);
                Component->SetMobility(EComponentMobility::Movable);
                if (!Native) Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                if (auto* Instances = Cast<UInstancedStaticMeshComponent>(Component)) Instances->bDisableCollision = true;
                Actor->SetRootComponent(Component);
                Actor->AddInstanceComponent(Component);
                Component->RegisterComponent();
            } else {
                auto* Component = NewObject<UDynamicMeshComponent>(Actor);
                Component->SetMobility(EComponentMobility::Movable);
                Component->SetEnableRaytracing(true);
                Component->SetTangentsType(EDynamicMeshComponentTangentsMode::AutoCalculated);
                Component->SetVertexColorSpaceTransformMode(EDynamicMeshVertexColorTransformMode::NoTransform);
                Actor->SetRootComponent(Component);
                Actor->AddInstanceComponent(Component);
                Component->RegisterComponent();
            }
        }
        Actor->SetActorHiddenInGame(!Desc.visible);
        FMatrix Matrix;
        for (int R = 0; R < 4; ++R) for (int C = 0; C < 4; ++C) Matrix.M[R][C] = Desc.transform[R * 4 + C];
        Actor->SetActorTransform(FTransform(Matrix));
        if (Keep) {
            if (Instanced) SetInstances(Actor, *Geometry, [&]() -> UStaticMesh* {
                const auto* Mirrored = MirroredMeshes.Find(Id); return Mirrored ? Mirrored->Get() : nullptr; });
        } else if (Native) {
            auto* Mesh = LoadObject<UStaticMesh>(nullptr, UTF8_TO_TCHAR(Desc.native_asset));
            if (!Mesh) { Error = TEXT("Native StaticMesh not found in cooked content."); return false; }
            if ((Desc.flags & HDUE_MESH_REQUIRE_NANITE) && !Mesh->HasValidNaniteData()) { Error = TEXT("Native asset has no cooked Nanite data."); return false; }
            UE_LOG(LogTemp, Display, TEXT("hdUE native mesh %s: NaniteData=%d"), *Mesh->GetPathName(), Mesh->HasValidNaniteData());
            Actor->FindComponentByClass<UStaticMeshComponent>()->SetStaticMesh(Mesh);
        } else if (Static) {
            uint64 Bytes = 0;
            Actor->FindComponentByClass<UStaticMeshComponent>()->SetStaticMesh(HdUECreateStaticMesh(Welded[Index % Window], Bytes));
            MirroredMeshes.Remove(Id);
            if (Instanced) {
                // Later transform updates carry no vertices, so an instanced
                // mesh with any mirrored instance keeps both versions.
                const bool Mirrored = Geometry->Instances.ContainsByPredicate([](const FMatrix& M) { return M.RotDeterminant() < 0; });
                if (Mirrored) {
                    auto Reflected = Source(Desc, *Geometry); Reflected.MirrorX = true;
                    FHdueStaticGeometry Weld; HdUEWeldGeometry(Reflected, Weld);
                    uint64 More = 0;
                    MirroredMeshes.Add(Id, TStrongObjectPtr<UStaticMesh>(HdUECreateStaticMesh(Weld, More))); Bytes += More;
                }
                SetInstances(Actor, *Geometry, [&]() -> UStaticMesh* {
                    const auto* Mirror = MirroredMeshes.Find(Id); return Mirror ? Mirror->Get() : nullptr; });
            }
            StaticBytes.Add(Id, Bytes);
            ++GeometryRevisions.FindOrAdd(Id); ++GeometryUploads;
        } else {
            using namespace UE::Geometry;
            FDynamicMesh3 Mesh;
            Mesh.EnableAttributes();
            Mesh.Attributes()->SetNumNormalLayers(1);
            Mesh.Attributes()->SetNumUVLayers(1);
            Mesh.Attributes()->EnablePrimaryColors();
            auto* Colors = Mesh.Attributes()->PrimaryColors();
            auto* NormalOverlay = Mesh.Attributes()->PrimaryNormals();
            auto* UVOverlay = Mesh.Attributes()->PrimaryUV();
            for (uint32 V = 0; V < Desc.vertex_count; ++V) Mesh.AppendVertex(FVector3d(Desc.positions[V * 3], Desc.positions[V * 3 + 1], Desc.positions[V * 3 + 2]));
            for (uint32 I = 0; I < Desc.index_count; I += 3) {
                const FIndex3i Vertices(Desc.indices[I], Desc.indices[I + 1], Desc.indices[I + 2]);
                const int32 Triangle = Mesh.AppendTriangle(Vertices);
                if (Triangle < 0) continue;
                const FVector3f FaceNormal = FVector3f(Mesh.GetTriNormal(Triangle));
                FIndex3i NormalIds, UVIds, ColorIds;
                for (int C = 0; C < 3; ++C) {
                    const auto V = Vertices[C];
                    const FVector3f Normal = Desc.normals ? FVector3f(Desc.normals[V * 3], Desc.normals[V * 3 + 1], Desc.normals[V * 3 + 2]) : FaceNormal;
                    const FVector2f UV = Desc.uv ? FVector2f(Desc.uv[V * 2], Desc.uv[V * 2 + 1]) : FVector2f::ZeroVector;
                    NormalIds[C] = NormalOverlay->AppendElement(Normal);
                    UVIds[C] = UVOverlay->AppendElement(UV);
                    const float* Color = Geometry && Geometry->ColorSource ? Geometry->ColorSource + V*4 : nullptr;
                    ColorIds[C] = Colors->AppendElement(Color ? FVector4f(FMath::Sqrt(FMath::Clamp(Color[0],0.f,1.f)), FMath::Sqrt(FMath::Clamp(Color[1],0.f,1.f)),
                        FMath::Sqrt(FMath::Clamp(Color[2],0.f,1.f)), FMath::Clamp(Color[3],0.f,1.f)) : FVector4f(1.f, 0.f, 0.f, 1.f));
                }
                NormalOverlay->SetTriangle(Triangle, NormalIds);
                UVOverlay->SetTriangle(Triangle, UVIds);
                Colors->SetTriangle(Triangle, ColorIds);
            }
            Actor->FindComponentByClass<UDynamicMeshComponent>()->SetMesh(MoveTemp(Mesh));
            ++GeometryRevisions.FindOrAdd(Id); ++GeometryUploads;
        }
        MeshMaterials.Add(Id, Desc.material_id ? UTF8_TO_TCHAR(Desc.material_id) : TEXT(""));
        if (Desc.flags & HDUE_MESH_DOUBLE_SIDED) DoubleSidedMeshes.Add(Id); else DoubleSidedMeshes.Remove(Id);
    }
    for (uint32 Index = 0; Index < Batch.light_count; ++Index) {
        const auto& Desc = Batch.lights[Index];
        if (!Desc.id || Desc.type > HDUE_CAMERA_DISTANT_LIGHT) { Error = TEXT("Unsupported light."); return false; }
        const FString Id = UTF8_TO_TCHAR(Desc.id);
        Remove(Id);
        auto* Actor = World->SpawnActor<AActor>();
        Actors.Add(Id, Actor);
        ULightComponent* Light = (Desc.type == HDUE_DISTANT_LIGHT || Desc.type == HDUE_CAMERA_DISTANT_LIGHT) ? static_cast<ULightComponent*>(NewObject<UDirectionalLightComponent>(Actor)) :
            Desc.type == HDUE_SPHERE_LIGHT ? static_cast<ULightComponent*>(NewObject<UPointLightComponent>(Actor)) : static_cast<ULightComponent*>(NewObject<URectLightComponent>(Actor));
        Light->SetMobility(EComponentMobility::Movable);
        Actor->SetRootComponent(Light); Actor->AddInstanceComponent(Light);
        Light->RegisterComponent();
        Light->SetLightColor(FLinearColor(Desc.color[0], Desc.color[1], Desc.color[2]));
        Light->SetIntensity(FMath::Max(0.f, Desc.intensity));
        Actor->SetActorLocation(FVector(Desc.position[0], Desc.position[1], Desc.position[2]));
        Actor->SetActorRotation(FVector(Desc.direction[0], Desc.direction[1], Desc.direction[2]).Rotation());
        Actor->SetActorHiddenInGame(!Desc.visible);
        if (Desc.type == HDUE_CAMERA_DISTANT_LIGHT)
            CameraLightDirections.Add(Id, FVector(Desc.direction[0], Desc.direction[1], Desc.direction[2]));
        if (auto* Point = Cast<UPointLightComponent>(Light)) { Point->SetAttenuationRadius(100000); Point->SetSourceRadius(FMath::Max(0.1f, Desc.width_cm)); }
        if (auto* Rect = Cast<URectLightComponent>(Light)) { Rect->SetSourceWidth(Desc.width_cm); Rect->SetSourceHeight(Desc.height_cm); Rect->SetAttenuationRadius(100000); }
    }
    BindMaterials();
    return true;
}
void FHdueScene::UpdateCameraLights(const FVector& Eye, const FVector& Target, const FVector& Up) {
    Lighting->UpdateCamera(Eye,Target,Up);
    const FVector Forward = (Target - Eye).GetSafeNormal();
    const FVector Right = FVector::CrossProduct(Up, Forward).GetSafeNormal();
    const FVector CameraUp = FVector::CrossProduct(Forward, Right).GetSafeNormal();
    for (const auto& Entry : CameraLightDirections) {
        AActor* Actor = Actors.FindRef(Entry.Key);
        if (!IsValid(Actor)) continue;
        const FVector Direction = (Forward * Entry.Value.X + Right * Entry.Value.Y + CameraUp * Entry.Value.Z).GetSafeNormal();
        Actor->SetActorLocationAndRotation(Eye, Direction.Rotation());
    }
}
