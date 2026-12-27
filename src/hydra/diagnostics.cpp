// Lists what the renderer approximates or cannot draw, with a way out.
#include "delegate.h"
#include <cstdio>
#include <sstream>

PXR_NAMESPACE_OPEN_SCOPE
namespace {
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (static_cast<unsigned char>(c) < 0x20) { char code[8]; std::snprintf(code, sizeof(code), "\\u%04x", c); out += code; }
        else out += c;
    }
    return out + '"';
}
}
std::string HdUEDiagnosticsJson(const HdUEState& state) {
    std::map<std::string, int> counts; std::ostringstream items; bool comma = false;
    const auto add = [&](const std::string& path, const HdUENote& note) {
        ++counts[note.code];
        items << (comma ? ",\n  " : "\n  ") << "{\"path\": " << quoted(path) << ", \"code\": " << quoted(note.code) << ", \"message\": " << quoted(note.message) << "}";
        comma = true;
    };
    const auto natives = state.setting<VtDictionary>("nativeMaterialAssets", {});
    for (const auto& [id, material] : state.materials) if (!natives.count(id)) for (const auto& note : material.notes) add(id, note);
    for (const auto& [id, mesh] : state.meshes) for (const auto& note : mesh.notes) add(mesh.scenePath, note);
    for (const auto& [path, notes] : state.notes) for (const auto& note : notes) add(path, note);
    if (state.textureStatus.failed) add("/", {"texture-failed", std::to_string(state.textureStatus.failed) + " image loads failed; the most recent is " + state.textureStatus.failure + ". Check the path and convert the file to PNG, JPEG, TGA or EXR."});
    std::ostringstream out; out << "{\"counts\": {"; comma = false;
    for (const auto& [code, count] : counts) { out << (comma ? ", " : "") << quoted(code) << ": " << count; comma = true; }
    out << "}, \"items\": [" << items.str() << "\n]}";
    return out.str();
}
PXR_NAMESPACE_CLOSE_SCOPE
