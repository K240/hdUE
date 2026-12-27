// Reads UsdPreviewSurface networks. MaterialX surfaces without a preview
// surface are approximated by the same inputs.
#include "preview_material.h"
#include "pxr/imaging/hd/material.h"
#include "pxr/base/gf/matrix3d.h"
#include "pxr/base/gf/vec2f.h"
#include "pxr/base/gf/vec4f.h"
#include "pxr/usd/sdf/assetPath.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

PXR_NAMESPACE_OPEN_SCOPE
namespace {
using Node = HdMaterialNode2;
struct Reader {
    const HdMaterialNetwork2& network;
    HdUEMaterialData& data;
    std::set<std::string> noted;
    bool uvChosen = false;

    void note(const std::string& code, const std::string& message) {
        if (noted.insert(code + message).second) data.notes.push_back({code, message});
    }
    static VtValue parameter(const Node& node, const char* name) {
        const auto it = node.parameters.find(TfToken(name)); return it == node.parameters.end() ? VtValue() : it->second;
    }
    template<class T> static T get(const Node& node, const char* name, T fallback) {
        const auto v = parameter(node, name); return v.IsHolding<T>() ? v.UncheckedGet<T>() : fallback;
    }
    static std::string text(const Node& node, const char* name, const std::string& fallback = "") {
        const auto v = parameter(node, name);
        return v.IsHolding<TfToken>() ? v.UncheckedGet<TfToken>().GetString() : v.IsHolding<std::string>() ? v.UncheckedGet<std::string>() : fallback;
    }
    const Node* upstream(const Node& node, const char* input, std::string* output = nullptr) const {
        const auto it = node.inputConnections.find(TfToken(input));
        if (it == node.inputConnections.end() || it->second.empty()) return nullptr;
        const auto found = network.nodes.find(it->second.front().upstreamNode);
        if (found == network.nodes.end()) return nullptr;
        if (output) *output = it->second.front().upstreamOutputName.GetString();
        return &found->second;
    }
    static bool file(const Node& node, HdUETextureData& out) {
        const auto v = parameter(node, "file");
        if (!v.IsHolding<SdfAssetPath>()) return false;
        const auto& asset = v.UncheckedGet<SdfAssetPath>();
        out.file = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        return !out.file.empty();
    }
    void useUV(const std::string& name) {
        if (name.empty()) return;
        if (uvChosen && data.uvPrimvar != name)
            note("uv-sets", "uses the UV sets '" + data.uvPrimvar + "' and '" + name + "'; only '" + data.uvPrimvar + "' is applied. Bake the maps to one UV set.");
        else { data.uvPrimvar = name; uvChosen = true; }
    }
    // Composes UsdTransform2d nodes down to the primvar reader.
    void coordinates(const Node& texture, HdUETextureData& out) {
        GfMatrix3d total(1);
        const Node* node = upstream(texture, "st");
        for (int depth = 0; node && depth < 8; ++depth) {
            const auto type = node->nodeTypeId.GetString();
            if (type == "UsdTransform2d") {
                const auto scale = get(*node, "scale", GfVec2f(1)), move = get(*node, "translation", GfVec2f(0));
                const double angle = get(*node, "rotation", 0.f) * 3.14159265358979323846 / 180, c = std::cos(angle), s = std::sin(angle);
                // Row vectors: scale, then rotate, then translate.
                total = GfMatrix3d(scale[0] * c, scale[0] * s, 0, -scale[1] * s, scale[1] * c, 0, move[0], move[1], 1) * total;
                node = upstream(*node, "in");
            } else {
                if (type == "UsdPrimvarReader_float2") useUV(text(*node, "varname", "st"));
                else note("uv-node", "reads UVs from the unsupported node " + type + "; the primvar '" + data.uvPrimvar + "' is used.");
                break;
            }
        }
        out.uv = {float(total[0][0]), float(total[1][0]), float(total[2][0]), float(total[0][1]), float(total[1][1]), float(total[2][1])};
    }
    // Hydra hosts that move sourceColorSpace to the asset, such as Houdini,
    // and MaterialX carry the color space beside the file parameter.
    uint32_t colorSpace(const Node& node, uint32_t fallback) {
        auto space = text(node, "sourceColorSpace");
        if (space.empty() || space == "auto") space = text(node, "colorSpace:file", space);
        std::transform(space.begin(), space.end(), space.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (space.empty() || space == "auto") return fallback;
        if (space.find("srgb") != std::string::npos && space.find("lin") == std::string::npos) return HDUE_COLOR_SRGB;
        if (space != "raw" && space != "data" && space != "identity" && space.find("lin_rec709") == std::string::npos && space.find("lin_srgb") == std::string::npos)
            note("color-space", "has an image in the color space '" + space + "', which is read as linear Rec.709. Convert it to sRGB or raw.");
        return HDUE_COLOR_RAW;
    }
    static uint32_t channel(const std::string& output) { return output == "g" ? 1 : output == "b" ? 2 : output == "a" ? 3 : 0; }
    // Returns whether an image drives the input.
    bool image(const Node& surface, const char* input, uint32_t slot) {
        std::string output;
        const Node* node = upstream(surface, input, &output);
        if (!node) return false;
        const auto type = node->nodeTypeId.GetString();
        auto& out = data.textures[slot];
        if (type != "UsdUVTexture") {
            if (type.rfind("UsdPrimvarReader_float3", 0) == 0 || type.rfind("UsdPrimvarReader_float4", 0) == 0) {
                if (slot == HDUE_MAP_BASE_COLOR) { data.colorPrimvar = text(*node, "varname", "displayColor"); out.scale = {1, 1, 1, 1}; data.maps = true; return true; }
            } else if (type.rfind("UsdPrimvarReader_float", 0) == 0 && slot == HDUE_MAP_OPACITY && text(*node, "varname") == "displayOpacity") {
                data.vertexOpacity = data.translucent = data.maps = true; return true;
            }
            note("input-node", std::string(input) + " is connected to the unsupported node " + type + "; its constant is used. Bake it to an image.");
            return false;
        }
        const bool scalar = slot >= HDUE_MAP_ROUGHNESS;
        const auto scale = get(*node, "scale", GfVec4f(1)), bias = get(*node, "bias", GfVec4f(0));
        const uint32_t c = scalar ? channel(output) : 0;
        if (!file(*node, out)) {
            const auto fallback = get(*node, "fallback", GfVec4f(0, 0, 0, 1));
            note("texture-missing", std::string(input) + " has a texture without a file; its fallback is used.");
            for (int i = 0; i < 4; ++i) { out.scale[i] = 0; out.bias[i] = fallback[scalar ? c : i]; }
            data.maps = true; return true;
        }
        if (out.file.find("<UDIM>") != std::string::npos) note("udim", std::string(input) + " uses UDIM tiles, which the preview material cannot load. Bake one image, or prepare the material with the MaterialX import.");
        if (!scalar && output != "rgb" && !output.empty()) note("texture-output", std::string(input) + " reads the single channel '" + output + "'; its RGB is used.");
        out.channel = c;
        for (int i = 0; i < 4; ++i) { out.scale[i] = scale[scalar ? c : i]; out.bias[i] = bias[scalar ? c : i]; }
        out.space = colorSpace(*node, HDUE_COLOR_AUTO);
        const auto wrap = [&](const char* name) {
            const auto mode = text(*node, name, "useMetadata");
            if (mode == "mirror" || mode == "black") note("wrap-mode", std::string(input) + " uses the wrap mode '" + mode + "'; " + (mode == "black" ? "clamp" : "repeat") + " is used.");
            return uint32_t(mode == "clamp" || mode == "black" ? HDUE_WRAP_CLAMP : HDUE_WRAP_REPEAT);
        };
        out.wrapS = wrap("wrapS"); out.wrapT = wrap("wrapT");
        coordinates(*node, out);
        return true;
    }
    void constant(uint32_t slot, float x, float y, float z) { data.textures[slot] = {}; data.textures[slot].scale = {x, y, z, 1}; }

    void preview(const Node& node) {
        data.source = "preview";
        data.color = get(node, "diffuseColor", GfVec3f(.18f));
        // hdUE has always drawn an unauthored diffuseColor lighter than USD.
        if (parameter(node, "diffuseColor").IsEmpty()) data.color = GfVec3f(.7f);
        data.metallic = get(node, "metallic", 0.f); data.roughness = get(node, "roughness", .5f);
        data.opacity = get(node, "opacity", 1.f); data.emissive = get(node, "emissiveColor", GfVec3f(0));
        data.opacityThreshold = get(node, "opacityThreshold", 0.f);
        const bool specular = get(node, "useSpecularWorkflow", 0) != 0;
        const float ior = get(node, "ior", 1.5f), ratio = (ior - 1) / (ior + 1), f0 = std::clamp(ratio * ratio, 0.f, 1.f);
        HdUEFillConstants(data, f0);
        const auto simple = [&](const HdUETextureData& t) {
            return t.space != HDUE_COLOR_RAW && t.wrapS == HDUE_WRAP_REPEAT && t.wrapT == HDUE_WRAP_REPEAT && t.bias == std::array<float, 4>{} && t.uv == HdUETextureData().uv;
        };
        if (image(node, "diffuseColor", HDUE_MAP_BASE_COLOR)) {
            const auto& t = data.textures[HDUE_MAP_BASE_COLOR];
            data.texture = t.file; data.color = GfVec3f(t.scale[0], t.scale[1], t.scale[2]); data.maps |= !simple(t);
        }
        if (image(node, "emissiveColor", HDUE_MAP_EMISSIVE)) {
            const auto& t = data.textures[HDUE_MAP_EMISSIVE];
            data.emissiveTexture = t.file; data.emissive = GfVec3f(t.scale[0], t.scale[1], t.scale[2]); data.maps |= !simple(t);
        }
        if (specular) {
            const auto tint = get(node, "specularColor", GfVec3f(0)); constant(HDUE_MAP_SPECULAR, tint[0], tint[1], tint[2]);
            image(node, "specularColor", HDUE_MAP_SPECULAR); constant(HDUE_MAP_METALLIC, 0, 0, 0); data.maps = true;
        } else {
            data.maps |= image(node, "metallic", HDUE_MAP_METALLIC) || std::abs(ior - 1.5f) > 1e-4f;
        }
        data.maps |= image(node, "roughness", HDUE_MAP_ROUGHNESS);
        data.maps |= image(node, "normal", HDUE_MAP_NORMAL);
        const bool cutout = image(node, "opacity", HDUE_MAP_OPACITY);
        finishOpacity(cutout);
        if (cutout && data.opacityThreshold <= 0)
            note("opacity-blend", "blends its opacity image. Set opacityThreshold (for example 0.5) for leaves, fences and signs: it is faster and receives full lighting.");
        if (text(node, "opacityMode", "transparent") == "presence" && data.translucent) note("opacity-mode", "opacityMode 'presence' is drawn as 'transparent'; highlights stay visible.");
        if (get(node, "clearcoat", 0.f) > 0 || upstream(node, "clearcoat")) note("clearcoat", "clearcoat is not drawn. Use a prepared Substrate material when it matters.");
        if (upstream(node, "displacement") || get(node, "displacement", 0.f) != 0) note("displacement", "displacement is not applied. Displace the mesh before the render.");
        if (upstream(node, "occlusion")) note("occlusion", "the occlusion map is skipped because the renderer computes occlusion itself.");
    }
    void finishOpacity(bool textured) {
        if (data.opacityThreshold > 0) {
            // A constant opacity either passes the test everywhere or nowhere.
            data.maps |= textured || data.vertexOpacity || data.opacity < 1;
        } else if (textured || data.opacity < 1) { data.translucent = true; data.maps |= textured; }
    }

    // MaterialX. A color or scalar network is folded into
    // (image * scale + bias) * vertex color, with means for what varies in
    // other ways. That keeps tints, weights and tiling of ordinary materials.
    struct Term {
        HdUETextureData image;  // no file: constant, held by bias
        GfVec3f scale{0}, bias{0};
        std::string vertex;
        bool constant() const { return image.file.empty() && vertex.empty(); }
        GfVec3f mean() const { return scale * .5f + bias; }
    };
    static GfVec3f vector(const VtValue& v, GfVec3f fallback) {
        if (v.IsHolding<float>()) return GfVec3f(v.UncheckedGet<float>());
        if (v.IsHolding<GfVec3f>()) return v.UncheckedGet<GfVec3f>();
        if (v.IsHolding<GfVec4f>()) { const auto& c = v.UncheckedGet<GfVec4f>(); return GfVec3f(c[0], c[1], c[2]); }
        if (v.IsHolding<GfVec2f>()) { const auto& c = v.UncheckedGet<GfVec2f>(); return GfVec3f(c[0], c[1], 0); }
        return fallback;
    }
    static GfVec3f times(const GfVec3f& a, const GfVec3f& b) { return GfCompMult(a, b); }
    static Term scaled(Term t, const GfVec3f& by) { t.scale = times(t.scale, by); t.bias = times(t.bias, by); return t; }
    Term approximate(const std::string& what) { note("materialx-node", what); return {}; }
    Term input(const Node& node, const char* name, float fallback, int depth) {
        std::string output;
        if (const Node* next = upstream(node, name, &output)) return evaluate(*next, output, depth + 1);
        Term t; t.bias = vector(parameter(node, name), GfVec3f(fallback)); return t;
    }
    // The product keeps the image of one factor and the vertex color of either.
    Term product(Term a, Term b) {
        if (b.constant()) return scaled(a, b.bias);
        if (a.constant()) return scaled(b, a.bias);
        if (a.image.file.empty()) std::swap(a, b);
        if (b.image.file.empty()) {
            if (a.vertex.empty()) { a.vertex = b.vertex; return scaled(a, b.bias); }
            note("materialx-node", "multiplies two vertex colors; the first is used."); return scaled(a, b.bias);
        }
        note("materialx-node", "multiplies two images; the second is replaced by a middle grey. Bake the result to keep it.");
        if (a.vertex.empty()) a.vertex = b.vertex;
        return scaled(a, b.mean());
    }
    Term sum(Term a, Term b, float sign) {
        b = scaled(b, GfVec3f(sign));
        if (a.constant()) std::swap(a, b);
        if (!b.constant()) note("materialx-node", "adds two varying inputs; the second is replaced by its mean.");
        // A vertex color multiplies the whole term; only a white one is exact.
        a.bias += b.constant() ? b.bias : b.mean(); return a;
    }
    Term evaluate(const Node& node, const std::string& output, int depth) {
        const auto type = node.nodeTypeId.GetString();
        const auto is = [&](const char* name) { return type.rfind(std::string("ND_") + name + "_", 0) == 0; };
        if (depth > 24) return approximate("the MaterialX network is too deep; the rest is ignored.");
        if (is("image") || is("tiledimage") || is("gltf_colorimage") || type == "UsdUVTexture" || type == "ND_UsdUVTexture" || type == "ND_UsdUVTexture_23") {
            Term t; if (!mtlxImage(node, output, t.image)) { t.bias = vector(parameter(node, "default"), GfVec3f(0)); note("texture-missing", "has a MaterialX image without a file; its default is used."); return t; }
            t.scale = GfVec3f(1); return t;
        }
        if (is("geompropvalue") || is("geomcolor")) {
            if (type.find("color") == std::string::npos && type.find("vector3") == std::string::npos) {
                Term t; t.bias = vector(parameter(node, "default"), GfVec3f(1));
                note("materialx-node", "reads the scalar primvar '" + text(node, "geomprop", "?") + "', which is replaced by its default."); return t;
            }
            Term t; t.vertex = is("geomcolor") ? "displayColor" : text(node, "geomprop", "displayColor"); t.bias = GfVec3f(1); return t;
        }
        if (is("constant")) return input(node, "value", 0, depth);
        if (is("multiply")) return product(input(node, "in1", 0, depth), input(node, "in2", 1, depth));
        if (is("add")) return sum(input(node, "in1", 0, depth), input(node, "in2", 0, depth), 1);
        if (is("subtract")) return sum(input(node, "in1", 0, depth), input(node, "in2", 0, depth), -1);
        if (is("divide")) {
            const auto a = input(node, "in1", 0, depth), b = input(node, "in2", 1, depth); auto by = b.constant() ? b.bias : b.mean();
            for (int i = 0; i < 3; ++i) by[i] = std::abs(by[i]) > 1e-6f ? 1 / by[i] : 0;
            return scaled(a, by);
        }
        if (is("mix")) {
            const auto a = input(node, "bg", 0, depth), b = input(node, "fg", 0, depth), m = input(node, "mix", 0, depth);
            if (!m.constant()) note("materialx-node", "mixes by a varying mask, which is replaced by its mean. Bake the result to keep the pattern.");
            auto w = m.constant() ? m.bias : m.mean(); GfVec3f rest;
            for (int i = 0; i < 3; ++i) { w[i] = std::clamp(w[i], 0.f, 1.f); rest[i] = 1 - w[i]; }
            // The image of the heavier side stays; the other becomes its mean.
            const bool first = (rest[0] >= w[0] && !a.constant()) || b.constant();
            const auto& keep = first ? a : b; const auto& other = first ? b : a;
            if (!other.constant()) note("materialx-node", "mixes two varying inputs; the weaker one is replaced by its mean.");
            auto t = scaled(keep, first ? rest : w); t.bias += times(other.constant() ? other.bias : other.mean(), first ? w : rest); return t;
        }
        if (is("power")) {
            auto t = input(node, "in1", 0, depth); const auto p = input(node, "in2", 1, depth);
            const auto e = p.constant() ? p.bias : p.mean();
            if (t.constant()) { for (int i = 0; i < 3; ++i) t.bias[i] = std::pow(std::max(t.bias[i], 0.f), e[i]); return t; }
            note("materialx-node", "raises an image to a power; a scale that agrees at its mean is used.");
            GfVec3f by; const auto m = t.mean(); for (int i = 0; i < 3; ++i) by[i] = std::pow(std::clamp(m[i], .05f, 1.f), e[i] - 1);
            return scaled(t, by);
        }
        if (is("noise2d") || is("noise3d") || is("fractal3d") || is("cellnoise2d") || is("cellnoise3d") || is("worleynoise2d") || is("worleynoise3d")) {
            note("materialx-node", "uses procedural noise, which is replaced by its mean. Bake the material to keep it.");
            Term t; t.bias = is("noise2d") || is("noise3d") ? vector(parameter(node, "pivot"), GfVec3f(0)) : is("fractal3d") ? GfVec3f(0) : GfVec3f(.5f); return t;
        }
        if (is("clamp") || is("smoothstep") || is("max") || is("min") || is("absval") || is("invert")) {
            auto t = input(node, is("max") || is("min") ? "in1" : "in", 0, depth);
            if (is("invert")) { const auto amount = vector(parameter(node, "amount"), GfVec3f(1)); t = scaled(t, GfVec3f(-1)); t.bias += amount; return t; }
            if (!t.constant()) { if (!is("clamp")) note("materialx-node", type + " is skipped for a varying input."); return t; }
            const auto low = vector(parameter(node, "low"), GfVec3f(0)), high = vector(parameter(node, "high"), GfVec3f(1)), second = vector(parameter(node, "in2"), GfVec3f(0));
            for (int i = 0; i < 3; ++i) {
                float& v = t.bias[i]; const float u = std::clamp((v - low[i]) / std::max(high[i] - low[i], 1e-6f), 0.f, 1.f);
                v = is("max") ? std::max(v, second[i]) : is("min") ? std::min(v, second[i]) : is("absval") ? std::abs(v) : is("smoothstep") ? u * u * (3 - 2 * u) : std::clamp(v, low[i], high[i]);
            }
            return t;
        }
        if (is("extract")) {
            auto t = input(node, "in", 0, depth); const int i = std::clamp(get(node, "index", 0), 0, 2);
            t.image.channel = uint32_t(i); t.scale = GfVec3f(t.scale[i]); t.bias = GfVec3f(t.bias[i]); return t;
        }
        // Saturation, conversion, reflectance curves and unknown nodes pass
        // their first input on.
        const bool exact = is("convert") || is("dot");
        for (const char* name : {"in", "in1", "fg", "bg"}) if (upstream(node, name) || !parameter(node, name).IsEmpty()) {
            if (!exact) note("materialx-node", "the MaterialX node " + type + " is skipped; its input is used as it is.");
            return input(node, name, 0, depth);
        }
        return approximate("the MaterialX node " + type + " has no approximation; black is used. Bake it to an image.");
    }
    bool mtlxImage(const Node& node, const std::string& output, HdUETextureData& out) {
        if (!file(node, out)) return false;
        if (out.file.find("<UDIM>") != std::string::npos) note("udim", "uses UDIM tiles, which the approximation cannot load. Prepare the material with the MaterialX import.");
        out.space = colorSpace(node, node.nodeTypeId.GetString().find("_color") != std::string::npos ? HDUE_COLOR_AUTO : HDUE_COLOR_RAW);
        out.channel = channel(output);
        const auto tiling = get(node, "uvtiling", GfVec2f(1)); out.uv = {tiling[0], 0, 0, 0, tiling[1], 0};
        const auto wrap = [&](const char* name) { return uint32_t(text(node, name, "periodic") == "clamp" ? HDUE_WRAP_CLAMP : HDUE_WRAP_REPEAT); };
        out.wrapS = wrap("uaddressmode"); out.wrapT = wrap("vaddressmode");
        // Scales and offsets of the coordinates, outermost first.
        const Node* uv = upstream(node, "texcoord");
        for (int depth = 0; uv && depth < 12; ++depth) {
            const auto type = uv->nodeTypeId.GetString();
            if (type.find("geompropvalue") != std::string::npos) { useUV(text(*uv, "geomprop", "st")); break; }
            if (type.find("texcoord") != std::string::npos) break;
            const bool multiply = type.rfind("ND_multiply_vector2", 0) == 0, add = type.rfind("ND_add_vector2", 0) == 0;
            if (!multiply && !add) { note("uv-node", "reads UVs from the unsupported node " + type + "; the plain UVs are used."); break; }
            const char* chain = upstream(*uv, "in1") ? "in1" : "in2"; const auto by = vector(parameter(*uv, chain[2] == '1' ? "in2" : "in1"), GfVec3f(multiply ? 1.f : 0.f));
            if (multiply) { out.uv[0] *= by[0]; out.uv[1] *= by[1]; out.uv[3] *= by[0]; out.uv[4] *= by[1]; }
            else { out.uv[2] += out.uv[0] * by[0] + out.uv[1] * by[1]; out.uv[5] += out.uv[3] * by[0] + out.uv[4] * by[1]; }
            uv = upstream(*uv, chain);
        }
        return true;
    }
    // Returns whether an image drives the input.
    bool materialXInput(const Node& surface, const char* name, uint32_t slot) {
        std::string output;
        const Node* node = upstream(surface, name, &output);
        if (!node) return false;
        auto& out = data.textures[slot];
        if (slot == HDUE_MAP_NORMAL) {
            if (node->nodeTypeId.GetString().find("normalmap") == std::string::npos) { note("materialx-input", "normal is driven by " + node->nodeTypeId.GetString() + ", which is ignored; only normal maps are read."); return false; }
            const Node* image = upstream(*node, "in"); HdUETextureData found;
            if (!image || !mtlxImage(*image, "", found)) { note("materialx-input", "has a normal map without an image; it is ignored."); return false; }
            found.space = HDUE_COLOR_RAW; const float strength = vector(parameter(*node, "scale"), GfVec3f(1))[0];
            found.scale = {2 * strength, 2 * strength, 2, 1}; found.bias = {-strength, -strength, -1, 0};
            out = found; return true;
        }
        const auto term = evaluate(*node, output, 0);
        if (!term.vertex.empty()) {
            if (slot == HDUE_MAP_BASE_COLOR) data.colorPrimvar = term.vertex;
            else note("materialx-input", std::string(name) + " reads vertex colors, which only the base color can; white is used.");
        }
        out = term.image;
        for (int i = 0; i < 3; ++i) { out.scale[i] = term.image.file.empty() ? term.bias[i] : term.scale[i]; out.bias[i] = term.image.file.empty() ? 0 : term.bias[i]; }
        return !out.file.empty();
    }
    void materialX(const Node& node, bool openPBR) {
        data.source = "materialx"; data.maps = true;
        note("materialx-approximation", "is a MaterialX surface without a UsdPreviewSurface. Its main inputs are approximated; prepare it with the MaterialX import, or add a preview surface, to control the look.");
        const auto weight = [&](const char* name, float fallback) { return get(node, name, fallback); };
        const auto tint = get(node, "base_color", GfVec3f(.8f)) * weight(openPBR ? "base_weight" : "base", 1.f);
        constant(HDUE_MAP_BASE_COLOR, tint[0], tint[1], tint[2]);
        const float amount = weight(openPBR ? "base_weight" : "base", 1.f);
        if (upstream(node, "base_color")) {
            auto& base = data.textures[HDUE_MAP_BASE_COLOR]; materialXInput(node, "base_color", HDUE_MAP_BASE_COLOR);
            for (int i = 0; i < 3; ++i) { base.scale[i] *= amount; base.bias[i] *= amount; }
        }
        const char* metal = openPBR ? "base_metalness" : "metalness"; constant(HDUE_MAP_METALLIC, weight(metal, 0.f), 0, 0); materialXInput(node, metal, HDUE_MAP_METALLIC);
        constant(HDUE_MAP_ROUGHNESS, weight("specular_roughness", openPBR ? .3f : .2f), 0, 0); materialXInput(node, "specular_roughness", HDUE_MAP_ROUGHNESS);
        const float ior = weight(openPBR ? "specular_ior" : "specular_IOR", 1.5f), ratio = (ior - 1) / (ior + 1), f0 = ratio * ratio * weight(openPBR ? "specular_weight" : "specular", 1.f);
        const auto specular = get(node, "specular_color", GfVec3f(1)) * f0; constant(HDUE_MAP_SPECULAR, specular[0], specular[1], specular[2]);
        const float strength = weight(openPBR ? "emission_luminance" : "emission", 0.f);
        const auto glow = get(node, "emission_color", GfVec3f(1)) * strength; constant(HDUE_MAP_EMISSIVE, glow[0], glow[1], glow[2]);
        if (strength > 0 && upstream(node, "emission_color")) {
            auto& light = data.textures[HDUE_MAP_EMISSIVE]; materialXInput(node, "emission_color", HDUE_MAP_EMISSIVE);
            for (int i = 0; i < 3; ++i) { light.scale[i] *= strength; light.bias[i] *= strength; }
        }
        constant(HDUE_MAP_NORMAL, 0, 0, 0); data.textures[HDUE_MAP_NORMAL].bias = {0, 0, 1, 0};
        materialXInput(node, openPBR ? "geometry_normal" : "normal", HDUE_MAP_NORMAL);
        const char* alpha = openPBR ? "geometry_opacity" : "opacity";
        const auto opacity = parameter(node, alpha);
        data.opacity = opacity.IsHolding<float>() ? opacity.UncheckedGet<float>() : opacity.IsHolding<GfVec3f>() ? opacity.UncheckedGet<GfVec3f>()[0] : 1.f;
        constant(HDUE_MAP_OPACITY, data.opacity, 0, 0);
        const bool cutout = materialXInput(node, alpha, HDUE_MAP_OPACITY);
        // MaterialX has no threshold; an image almost always means a cutout.
        if (cutout) data.opacityThreshold = .5f;
        if (weight(openPBR ? "transmission_weight" : "transmission", 0.f) > 0) note("transmission", "transmission is not approximated; the surface stays opaque. Use a prepared glass material.");
        finishOpacity(cutout);
        for (int i = 0; i < 3; ++i) { data.color[i] = data.textures[HDUE_MAP_BASE_COLOR].scale[i]; data.emissive[i] = data.textures[HDUE_MAP_EMISSIVE].scale[i]; }
        data.metallic = data.textures[HDUE_MAP_METALLIC].scale[0]; data.roughness = data.textures[HDUE_MAP_ROUGHNESS].scale[0];
    }
};
}
void HdUEFillConstants(HdUEMaterialData& data, float f0) {
    const auto constant = [&](uint32_t slot, float x, float y, float z) { data.textures[slot] = {}; data.textures[slot].scale = {x, y, z, 1}; };
    constant(HDUE_MAP_BASE_COLOR, data.color[0], data.color[1], data.color[2]);
    constant(HDUE_MAP_EMISSIVE, data.emissive[0], data.emissive[1], data.emissive[2]);
    constant(HDUE_MAP_ROUGHNESS, data.roughness, 0, 0); constant(HDUE_MAP_METALLIC, data.metallic, 0, 0);
    constant(HDUE_MAP_OPACITY, data.opacity, 0, 0); constant(HDUE_MAP_SPECULAR, f0, f0, f0);
    constant(HDUE_MAP_NORMAL, 0, 0, 0); data.textures[HDUE_MAP_NORMAL].bias = {0, 0, 1, 0};
}
HdUEMaterialData HdUEReadMaterial(const std::string& id, const VtValue& resource) {
    HdUEMaterialData data; data.id = id; data.source = "none";
    HdMaterialNetwork2 network;
    if (resource.IsHolding<HdMaterialNetwork2>()) network = resource.UncheckedGet<HdMaterialNetwork2>();
    else if (resource.IsHolding<HdMaterialNetworkMap>()) network = HdConvertToHdMaterialNetwork2(resource.UncheckedGet<HdMaterialNetworkMap>());
    Reader reader{network, data, {}};
    const auto find = [&](std::initializer_list<const char*> types) -> const Node* {
        for (const auto& [path, node] : network.nodes) for (const char* type : types) if (node.nodeTypeId == TfToken(type)) return &node;
        return nullptr;
    };
    if (const auto* node = find({"UsdPreviewSurface", "ND_UsdPreviewSurface_surfaceshader"})) reader.preview(*node);
    else if (const auto* standard = find({"ND_standard_surface_surfaceshader"})) reader.materialX(*standard, false);
    else if (const auto* open = find({"ND_open_pbr_surface_surfaceshader"})) reader.materialX(*open, true);
    else {
        std::string types; for (const auto& [path, node] : network.nodes) types += (types.empty() ? "" : ", ") + node.nodeTypeId.GetString();
        reader.note("material-unsupported", "has no UsdPreviewSurface, standard_surface or OpenPBR surface (" + (types.empty() ? "no network" : types) + "); a grey material is used. Add a UsdPreviewSurface.");
    }
    return data;
}
PXR_NAMESPACE_CLOSE_SCOPE
