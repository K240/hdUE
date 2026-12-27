#ifndef HDUE_EMISSION_API_H
#define HDUE_EMISSION_API_H
#include "hdue/bridge.h"
#ifdef __cplusplus
extern "C" {
#endif
#define HDUE_EMISSION_ABI_VERSION 1u
/* Emission of a generic preview material submitted through apply_scene.
 * Upserting the material again resets it to black. Strings are copied. */
typedef struct HdueEmission {
    uint32_t struct_size, reserved;
    const char* material_id;
    /* Optional image file. Null or empty selects a constant emission. */
    const char* texture_file;
    /* Linear Rec.709 radiance, or the texture scale. Alpha is ignored. */
    float color[4];
} HdueEmission;
typedef struct HdueEmissionBatch {
    uint32_t struct_size, emission_count;
    const HdueEmission* emissions;
} HdueEmissionBatch;
typedef struct HdueEmissionApi {
    uint32_t struct_size, abi_version;
    /* Owner thread. Validates the complete batch before changing any material.
       Successful edits cancel the current render; request a newer generation. */
    HdueResult (HDUE_CALL *apply)(HdueSession session, const HdueEmissionBatch* batch);
} HdueEmissionApi;
typedef HdueResult (HDUE_CALL *HdueGetEmissionApiFn)(uint32_t version, uint32_t capacity, HdueEmissionApi* api);
HDUE_EXPORT HdueResult HDUE_CALL hdue_get_emission_api(uint32_t version, uint32_t capacity, HdueEmissionApi* api);
#ifdef __cplusplus
}
#endif
#endif
