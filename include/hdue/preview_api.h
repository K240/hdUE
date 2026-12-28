#ifndef HDUE_PREVIEW_API_H
#define HDUE_PREVIEW_API_H
#include "hdue/bridge.h"
#ifdef __cplusplus
extern "C" {
#endif
#define HDUE_PREVIEW_ABI_VERSION 1u
enum { HDUE_COLOR_AUTO = 0, HDUE_COLOR_RAW = 1, HDUE_COLOR_SRGB = 2 };
enum { HDUE_WRAP_REPEAT = 0, HDUE_WRAP_CLAMP = 1 };
/* Slots of HduePreviewMaterial::textures. */
enum { HDUE_MAP_BASE_COLOR = 0, HDUE_MAP_EMISSIVE = 1, HDUE_MAP_SPECULAR = 2, HDUE_MAP_NORMAL = 3,
    HDUE_MAP_ROUGHNESS = 4, HDUE_MAP_METALLIC = 5, HDUE_MAP_OPACITY = 6, HDUE_MAP_COUNT = 7 };
enum { HDUE_PREVIEW_VERTEX_COLOR = 1, HDUE_PREVIEW_VERTEX_OPACITY = 2 };
/* value = sample * scale + bias, after color decoding. Without a file the
 * sample is one, so scale carries the constant. Scalar slots use one channel
 * and element 0 of scale and bias. */
typedef struct HdueTexture {
    const char* file;
    uint32_t color_space, wrap_s, wrap_t, channel;
    float scale[4], bias[4];
    /* u' = uv[0]*u + uv[1]*v + uv[2];  v' = uv[3]*u + uv[4]*v + uv[5]
       in USD's convention: v points up. */
    float uv[6];
} HdueTexture;
/* Complete UsdPreviewSurface inputs of a generic material in the NEXT
 * apply_scene, matched by id. Undescribed materials are unchanged. */
typedef struct HduePreviewMaterial {
    uint32_t struct_size, flags;
    const char* material_id;
    /* NORMAL is a tangent-space vector with +Y along USD's v. SPECULAR is F0
       of the dielectric part. */
    HdueTexture textures[HDUE_MAP_COUNT];
    /* Above zero: alpha test, otherwise blending when translucent is set. */
    float opacity_threshold;
    uint32_t translucent;
} HduePreviewMaterial;
typedef struct HduePreviewBatch {
    uint32_t struct_size, material_count;
    const HduePreviewMaterial* materials;
} HduePreviewBatch;
typedef struct HdueTextureOptions {
    /* Zero keeps the size of the file. Applies to textures loaded later. */
    uint32_t struct_size, max_resolution, mipmaps, reserved;
} HdueTextureOptions;
typedef struct HdueTextureStatus {
    uint32_t struct_size, textures, requests, cache_hits;
    uint32_t failed, reserved;
    uint64_t bytes;
    /* The most recent image that could not be loaded. */
    char failure[512];
} HdueTextureStatus;
typedef struct HduePreviewApi {
    uint32_t struct_size, abi_version;
    /* Owner thread. Strings are copied. Images are shared between materials. */
    HdueResult (HDUE_CALL *describe)(HdueSession session, const HduePreviewBatch* batch);
    HdueResult (HDUE_CALL *configure_textures)(const HdueTextureOptions* options);
    HdueResult (HDUE_CALL *get_texture_status)(HdueTextureStatus* status);
} HduePreviewApi;
typedef HdueResult (HDUE_CALL *HdueGetPreviewApiFn)(uint32_t version, uint32_t capacity, HduePreviewApi* api);
HDUE_EXPORT HdueResult HDUE_CALL hdue_get_preview_api(uint32_t version, uint32_t capacity, HduePreviewApi* api);
#ifdef __cplusplus
}
#endif
#endif
