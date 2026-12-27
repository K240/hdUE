#include "StaticGeometry.h"
#include "Engine/StaticMesh.h"
#include "MeshCardBuild.h"
#include "MeshCardRepresentation.h"
#include "PhysicsEngine/BodySetup.h"
#include "RayTracingDefinitions.h"
#include "RenderUtils.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"

namespace {
// Eight bits per channel. A square root keeps dark linear colors apart; the
// preview materials square the interpolated value again.
FColor HdUEEncodeVertexColor(const float* C) {
    const auto Encode = [](float V) { return uint8(FMath::RoundToInt(FMath::Sqrt(FMath::Clamp(V, 0.f, 1.f)) * 255.f)); };
    return FColor(Encode(C[0]), Encode(C[1]), Encode(C[2]), uint8(FMath::RoundToInt(FMath::Clamp(C[3], 0.f, 1.f) * 255.f)));
}
struct FCorner { FVector3f Position, Normal; FVector2f UV; FColor Color; int32 Side; };
bool Same(const FCorner& A, const FCorner& B) {
    return A.Position == B.Position && A.Normal == B.Normal && A.UV == B.UV && A.Color == B.Color && A.Side == B.Side;
}
}
void HdUEWeldGeometry(const FHdueStaticSource& Source, FHdueStaticGeometry& Out) {
    const uint32 Triangles = Source.IndexCount / 3;
    auto& Vertices = Out.Vertices; auto& Indices = Out.Indices; auto& Bounds = Out.Bounds;
    TArray<int32> Sides, Next, Buckets;
    Vertices.Reserve(Triangles); Indices.Reserve(Source.IndexCount);
    const uint32 BucketCount = FMath::RoundUpToPowerOfTwo(FMath::Max(16u, Triangles));
    Buckets.Init(INDEX_NONE, BucketCount);
    const float X = Source.MirrorX ? -1.f : 1.f;
    const auto Position = [&](uint32 V) { return FVector3f(Source.Positions[V*3]*X, Source.Positions[V*3+1], Source.Positions[V*3+2]); };
    for (uint32 T = 0; T < Triangles; ++T) {
        uint32 Ids[3] = {Source.Indices[T*3], Source.Indices[T*3+1], Source.Indices[T*3+2]};
        if (Source.MirrorX) Swap(Ids[1], Ids[2]);
        const FVector3f P[3] = {Position(Ids[0]), Position(Ids[1]), Position(Ids[2])};
        const FVector3f E1 = P[1]-P[0], E2 = P[2]-P[0];
        // A triangle that is degenerate in float space has no BLAS or raster area.
        const FVector3f Cross = FVector3f::CrossProduct(E2, E1);
        if (Cross.SizeSquared() <= 0.f || !FMath::IsFinite(Cross.SizeSquared())) continue;
        const FVector3f Face = Cross.GetUnsafeNormal();
        FVector2f UV[3];
        for (int32 C=0;C<3;++C) UV[C] = Source.UV ? FVector2f(Source.UV[Ids[C]*2], Source.UV[Ids[C]*2+1]) : FVector2f::ZeroVector;
        const FVector2f D1 = UV[1]-UV[0], D2 = UV[2]-UV[0];
        const float Det = D1.X*D2.Y - D2.X*D1.Y;
        FVector3f Tangent(0), Binormal(0);
        if (FMath::Abs(Det) > 1e-20f) {
            Tangent = (E1*D2.Y - E2*D1.Y) / Det;
            Binormal = (E2*D1.X - E1*D2.X) / Det;
            // Weight by area rather than by UV density.
            Tangent = Tangent.GetSafeNormal() * Cross.Size(); Binormal = Binormal.GetSafeNormal() * Cross.Size();
        }
        for (int32 C=0;C<3;++C) {
            const uint32 V = Ids[C];
            FVector3f Normal = Source.Normals ? FVector3f(Source.Normals[V*3]*X, Source.Normals[V*3+1], Source.Normals[V*3+2]).GetSafeNormal() : Face;
            if (Normal.IsNearlyZero()) Normal = Face;
            const FColor Color = Source.Colors ? HdUEEncodeVertexColor(Source.Colors+V*4) : FColor(255,255,255,255);
            const int32 Side = Det < 0 ? -1 : 1;
            const FCorner Corner{P[C], Normal, UV[C], Color, Side};
            const uint32 Hash = HashCombineFast(HashCombineFast(GetTypeHash(Corner.Position), GetTypeHash(Corner.Normal)), GetTypeHash(Corner.UV));
            int32& Head = Buckets[Hash & (BucketCount-1)];
            int32 Found = Head;
            while (Found != INDEX_NONE) {
                const auto& Old = Vertices[Found];
                if (Same(Corner, {Old.Position, Old.TangentZ, Old.UVs[0], Old.Color, Sides[Found]})) break;
                Found = Next[Found];
            }
            if (Found == INDEX_NONE) {
                Found = Vertices.AddDefaulted();
                auto& New = Vertices[Found];
                New.Position = Corner.Position; New.TangentX = FVector3f(0); New.TangentY = FVector3f(0); New.TangentZ = Normal;
                New.UVs[0] = Corner.UV; New.Color = Color;
                Sides.Add(Side); Next.Add(Head); Head = Found;
                Bounds += Corner.Position;
            }
            Vertices[Found].TangentX += Tangent; Vertices[Found].TangentY += Binormal;
            Indices.Add(uint32(Found));
        }
    }
    for (auto& V : Vertices) {
        const FVector3f B = V.TangentY;
        FVector3f T = (V.TangentX - V.TangentZ * FVector3f::DotProduct(V.TangentX, V.TangentZ)).GetSafeNormal();
        FVector3f Unused;
        if (T.IsNearlyZero()) V.TangentZ.FindBestAxisVectors(T, Unused);
        const FVector3f Y = FVector3f::CrossProduct(V.TangentZ, T);
        V.TangentX = T; V.TangentY = FVector3f::DotProduct(Y, B) < 0 ? -Y : Y;
    }
}
UStaticMesh* HdUECreateStaticMesh(const FHdueStaticGeometry& Geometry, uint64& OutBytes) {
    const auto& Vertices = Geometry.Vertices; const auto& Indices = Geometry.Indices; const auto& Bounds = Geometry.Bounds;
    if (Indices.IsEmpty()) return nullptr;
    auto* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
    Mesh->NeverStream = true; Mesh->bSupportRayTracing = true;
    FStaticMaterial Slot; Slot.UVChannelData = FMeshUVChannelInfo(1.f);   // texture streaming asks for it
    Mesh->GetStaticMaterials().Add(Slot);
    Mesh->SetRenderData(MakeUnique<FStaticMeshRenderData>());
    auto* Data = Mesh->GetRenderData();
    Data->AllocateLODResources(1);
    auto& LOD = Data->LODResources[0];
    LOD.VertexBuffers.StaticMeshVertexBuffer.SetUseFullPrecisionUVs(true);
    LOD.VertexBuffers.StaticMeshVertexBuffer.SetUseHighPrecisionTangentBasis(true);
    LOD.VertexBuffers.PositionVertexBuffer.Init(Vertices, false);
    FStaticMeshVertexBufferFlags Flags; Flags.bNeedsCPUAccess = false; Flags.bUseBackwardsCompatibleF16TruncUVs = false;
    LOD.VertexBuffers.StaticMeshVertexBuffer.Init(Vertices, 1, Flags);
    LOD.VertexBuffers.ColorVertexBuffer.Init(Vertices, false);
    LOD.bHasColorVertexData = true;
    const auto Stride = Vertices.Num() > 65535 ? EIndexBufferStride::Force32Bit : EIndexBufferStride::Force16Bit;
    LOD.IndexBuffer.SetIndices(Indices, Stride);
    auto& Section = LOD.Sections.AddDefaulted_GetRef();
    Section.FirstIndex = 0; Section.NumTriangles = Indices.Num()/3; Section.MinVertexIndex = 0; Section.MaxVertexIndex = Vertices.Num()-1;
    Section.MaterialIndex = 0; Section.bEnableCollision = false; Section.bCastShadow = true;
    const FVector3f Extent = Bounds.GetExtent();
    Data->Bounds = FBoxSphereBounds(FVector(Bounds.GetCenter()), FVector(Extent), Extent.Size());
    // Without cards a mesh is missing from the Lumen surface cache.
    LOD.CardRepresentationData = new FCardRepresentationData();
    auto& Cards = LOD.CardRepresentationData->MeshCardsBuildData;
    Cards.Bounds = FBox(Bounds); Cards.bMostlyTwoSided = true;
    MeshCardRepresentation::SetCardsFromBounds(Cards);
    if (IsRayTracingAllowed()) Data->InitializeRayTracingRepresentationFromRenderingLODs();
    Data->ScreenSize[0].Default = 1.f;
    Mesh->InitResources();
    Mesh->CalculateExtendedBounds();
    Mesh->CreateBodySetup();
    Mesh->GetBodySetup()->bNeverNeedsCookedCollisionData = true;
    Mesh->GetBodySetup()->CollisionTraceFlag = CTF_UseSimpleAsComplex;
    OutBytes = uint64(Vertices.Num()) * (12+16+8+4) + uint64(Indices.Num()) * (Stride == EIndexBufferStride::Force32Bit ? 4 : 2);
    return Mesh;
}
