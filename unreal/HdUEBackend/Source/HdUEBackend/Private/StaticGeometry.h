#pragma once
#include "CoreMinimal.h"
#include "StaticMeshResources.h"
class UStaticMesh;
/* Builds a render-only UStaticMesh from expanded or indexed triangle data.
   Identical corners are welded, tangents follow the UV set. Unlike a
   UDynamicMeshComponent, the result uses cached draw commands, cached shadow
   pages and one persistent ray tracing acceleration structure. */
struct FHdueStaticSource {
    const float* Positions = nullptr;
    const float* Normals = nullptr;   // optional
    const float* UV = nullptr;        // optional
    const float* Colors = nullptr;    // optional linear RGBA
    const uint32* Indices = nullptr;
    uint32 VertexCount = 0, IndexCount = 0;
    bool MirrorX = false;             // mirror the geometry and keep front faces
};
struct FHdueStaticGeometry {
    TArray<FStaticMeshBuildVertex> Vertices;
    TArray<uint32> Indices;
    FBox3f Bounds{ForceInit};
};
// Any thread.
void HdUEWeldGeometry(const FHdueStaticSource& Source, FHdueStaticGeometry& Out);
// Game thread. Returns null when no triangle has an area.
UStaticMesh* HdUECreateStaticMesh(const FHdueStaticGeometry& Geometry, uint64& OutBytes);
