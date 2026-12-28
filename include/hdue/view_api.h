#ifndef HDUE_VIEW_API_H
#define HDUE_VIEW_API_H
#include "hdue/bridge.h"
/* Optional extension: quality and output of the views rendered next. */
#ifdef __cplusplus
extern "C" {
#endif
#define HDUE_VIEW_ABI_VERSION 1u
typedef struct HdueViewOptions {
    uint32_t struct_size;
    /* Alpha is the coverage of opaque and masked geometry, averaged over the
       frames of a render; otherwise it is Unreal's scene color alpha. */
    uint32_t coverage_alpha;
    /* Unreal's post process values of the same names. */
    float final_gather_quality, reflection_quality, scene_lighting_quality, scene_detail;
    float max_trace_distance_cm;
    uint32_t max_reflection_bounces;
    /* Zero selects 8, or 16 with refraction. */
    uint32_t path_tracing_bounces;
    /* Of the indirect light; Unreal uses 1. Up to 16. */
    float lighting_update_speed;
} HdueViewOptions;
typedef struct HdueViewApi {
    uint32_t struct_size, abi_version;
    /* Owner thread. Set before request_render; kept until the next call. */
    HdueResult (HDUE_CALL *configure)(const HdueViewOptions* options);
} HdueViewApi;
typedef HdueResult (HDUE_CALL *HdueGetViewApiFn)(uint32_t version, uint32_t capacity, HdueViewApi* api);
HDUE_EXPORT HdueResult HDUE_CALL hdue_get_view_api(uint32_t version, uint32_t capacity, HdueViewApi* api);
#ifdef __cplusplus
}
#endif
#endif
