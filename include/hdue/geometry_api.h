#ifndef HDUE_GEOMETRY_API_H
#define HDUE_GEOMETRY_API_H
#include "hdue/bridge.h"
#ifdef __cplusplus
extern "C" {
#endif
#define HDUE_GEOMETRY_ABI_VERSION 1u
enum {
    /* The points change over time, or a surface effect edits the vertices.
       Keeps an updatable mesh component instead of a cached StaticMesh. */
    HDUE_GEOMETRY_DYNAMIC = 1,
    /* The mesh descriptor carries no vertices. Keep the uploaded geometry and
       update its transform, visibility, material and instances only. */
    HDUE_GEOMETRY_KEEP = 2
};
/* Additional data of a mesh in the NEXT apply_scene, matched by id. Meshes
 * that are not described keep the behaviour of ABI version 1: a dynamic mesh
 * without colors or instances. The colors must stay
 * valid until that apply_scene returns; everything else is copied. */
typedef struct HdueGeometry {
    uint32_t struct_size, flags;
    const char* id;
    /* Optional linear RGBA for every vertex of the mesh descriptor. */
    const float* colors;
    /* Row-major UE matrices (16 doubles each), applied before the mesh
       transform. Null draws the mesh once; a count of zero hides it. */
    const double* instances;
    /* Optional linear RGB for every instance. */
    const float* instance_colors;
    uint32_t instance_count, reserved;
} HdueGeometry;
typedef struct HdueGeometryBatch {
    uint32_t struct_size, geometry_count;
    const HdueGeometry* geometries;
} HdueGeometryBatch;
typedef struct HdueGeometryStatus {
    uint32_t struct_size, static_meshes, dynamic_meshes, instances;
    uint64_t geometry_bytes, reserved;
} HdueGeometryStatus;
typedef struct HdueGeometryApi {
    uint32_t struct_size, abi_version;
    /* Owner thread. Descriptions are consumed by the next apply_scene. */
    HdueResult (HDUE_CALL *describe)(HdueSession session, const HdueGeometryBatch* batch);
    HdueResult (HDUE_CALL *get_status)(HdueSession session, HdueGeometryStatus* status);
} HdueGeometryApi;
typedef HdueResult (HDUE_CALL *HdueGetGeometryApiFn)(uint32_t version, uint32_t capacity, HdueGeometryApi* api);
HDUE_EXPORT HdueResult HDUE_CALL hdue_get_geometry_api(uint32_t version, uint32_t capacity, HdueGeometryApi* api);
#ifdef __cplusplus
}
#endif
#endif
