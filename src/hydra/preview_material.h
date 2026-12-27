#pragma once
#include "hdue/preview_api.h"
#include "pxr/pxr.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/vt/value.h"
#include <array>
#include <string>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE
struct HdUETextureData {
    std::string file;
    uint32_t space = HDUE_COLOR_AUTO, wrapS = HDUE_WRAP_REPEAT, wrapT = HDUE_WRAP_REPEAT, channel = 0;
    std::array<float, 4> scale{1, 1, 1, 1}, bias{0, 0, 0, 0};
    std::array<float, 6> uv{1, 0, 0, 0, 1, 0};
    bool operator==(const HdUETextureData&) const = default;
};
// Code, for grouping, and an explanation with a way out.
struct HdUENote {
    std::string code, message;
    bool operator==(const HdUENote&) const = default;
};
struct HdUEMaterialData {
    std::string id, texture, emissiveTexture;
    GfVec3f color{0.7f}, emissive{0.f};
    float metallic = 0, roughness = 0.5f, opacity = 1;
    // The material needs more than the constants and plain images above.
    bool maps = false;
    std::array<HdUETextureData, HDUE_MAP_COUNT> textures;
    float opacityThreshold = 0;
    bool translucent = false, vertexOpacity = false;
    // Primvars that the mesh has to supply.
    std::string uvPrimvar = "st", colorPrimvar;
    std::string source;  // "preview", "materialx" or "none"
    std::vector<HdUENote> notes;
};
// Fills every texture slot from the constants of the material.
void HdUEFillConstants(HdUEMaterialData& data, float f0 = .04f);
HdUEMaterialData HdUEReadMaterial(const std::string& id, const VtValue& resource);
PXR_NAMESPACE_CLOSE_SCOPE
