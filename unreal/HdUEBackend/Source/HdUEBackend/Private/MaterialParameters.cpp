#include "Scene.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture2D.h"
#include "Textures.h"
#include "MaterialShared.h"
#include "RHI.h"
#include "RenderUtils.h"

HdueResult FHdueScene::SetMaterialParameters(const HdueMaterialUpdate& Update, FString& Error) {
    if (!Update.material_id || Update.parameter_count > 256 || (Update.parameter_count && !Update.parameters)) return HDUE_INVALID_ARGUMENT;
    const auto* Entry = Materials.Find(UTF8_TO_TCHAR(Update.material_id));
    auto* Material = Entry ? Cast<UMaterialInstanceDynamic>(Entry->Get()) : nullptr;
    if (!Material) { Error = TEXT("Material instance was not found in the scene."); return HDUE_INVALID_ARGUMENT; }
    TArray<FMaterialParameterInfo> Scalars, Vectors, Textures; TArray<FGuid> Guids;
    Material->GetAllScalarParameterInfo(Scalars, Guids); Guids.Empty();
    Material->GetAllVectorParameterInfo(Vectors, Guids); Guids.Empty();
    Material->GetAllTextureParameterInfo(Textures, Guids);
    const auto Has = [](const TArray<FMaterialParameterInfo>& Info, FName Name) {
        return Info.ContainsByPredicate([&](const auto& P) { return P.Name == Name && P.Association == EMaterialParameterAssociation::GlobalParameter; });
    };
    TSet<FName> Names;
    TArray<TStrongObjectPtr<UTexture>> LoadedTextures;
    for (uint32 I = 0; I < Update.parameter_count; ++I) {
        const auto& P = Update.parameters[I];
        if (!P.name || !*P.name || P.type > HDUE_PARAMETER_TEXTURE) return HDUE_INVALID_ARGUMENT;
        const FName Name(UTF8_TO_TCHAR(P.name));
        if (Names.Contains(Name)) { Error = TEXT("Duplicate material parameter."); return HDUE_INVALID_ARGUMENT; }
        Names.Add(Name);
        if (!Has(P.type == HDUE_PARAMETER_SCALAR ? Scalars : P.type == HDUE_PARAMETER_VECTOR ? Vectors : Textures, Name)) {
            Error = FString::Printf(TEXT("Unknown material parameter or wrong type: %s"), UTF8_TO_TCHAR(P.name)); return HDUE_INVALID_ARGUMENT;
        }
        for (uint32 C = 0; C < (P.type == HDUE_PARAMETER_SCALAR ? 1u : P.type == HDUE_PARAMETER_VECTOR ? 4u : 0u); ++C)
            if (!FMath::IsFinite(P.value[C])) return HDUE_INVALID_ARGUMENT;
        if (P.type == HDUE_PARAMETER_TEXTURE) {
            if (!P.texture_asset || !*P.texture_asset) return HDUE_INVALID_ARGUMENT;
            auto* Texture = LoadObject<UTexture>(nullptr, UTF8_TO_TCHAR(P.texture_asset));
            if (!Texture) { Error = TEXT("Cooked texture parameter asset was not found."); return HDUE_INVALID_ARGUMENT; }
            UTexture* Default = nullptr;
            Material->GetTextureParameterValue(FMaterialParameterInfo(Name), Default);
            if (!Default || Texture->VirtualTextureStreaming != Default->VirtualTextureStreaming ||
                (Texture->CompressionSettings == TC_Normalmap) != (Default->CompressionSettings == TC_Normalmap) || Texture->SRGB != Default->SRGB) {
                Error = TEXT("Texture override must match the slot's virtual, normal-map, and sRGB sampler kind."); return HDUE_INVALID_ARGUMENT;
            }
            LoadedTextures.Add(TStrongObjectPtr<UTexture>(Texture));
        }
    }
    int32 TextureIndex = 0;
    for (uint32 I = 0; I < Update.parameter_count; ++I) {
        const auto& P = Update.parameters[I]; const FName Name(UTF8_TO_TCHAR(P.name));
        if (P.type == HDUE_PARAMETER_SCALAR) Material->SetScalarParameterValue(Name, P.value[0]);
        else if (P.type == HDUE_PARAMETER_VECTOR) Material->SetVectorParameterValue(Name, FLinearColor(P.value[0], P.value[1], P.value[2], P.value[3]));
        else Material->SetTextureParameterValue(Name, LoadedTextures[TextureIndex++].Get());
    }
    SyncDoubleSided(UTF8_TO_TCHAR(Update.material_id));
    return HDUE_OK;
}
HdueResult FHdueScene::ApplyEmission(const HdueEmissionBatch& Batch, FString& Error) {
    if (Batch.struct_size != sizeof(Batch) || Batch.emission_count > 100000 || (Batch.emission_count && !Batch.emissions)) {
        Error = TEXT("Invalid emission batch."); return HDUE_INVALID_ARGUMENT;
    }
    struct FPrepared { FString Id; UMaterialInstanceDynamic* Material; FLinearColor Color; TStrongObjectPtr<UTexture2D> Texture; };
    TArray<FPrepared> Prepared;
    for (uint32 I = 0; I < Batch.emission_count; ++I) {
        const auto& D = Batch.emissions[I];
        if (D.struct_size != sizeof(D) || D.reserved || !D.material_id || !FMath::IsFinite(D.color[0]) ||
            !FMath::IsFinite(D.color[1]) || !FMath::IsFinite(D.color[2])) {
            Error = TEXT("Invalid emission descriptor or non-finite color."); return HDUE_INVALID_ARGUMENT;
        }
        const auto* Entry = Materials.Find(UTF8_TO_TCHAR(D.material_id));
        auto* Material = Entry ? Cast<UMaterialInstanceDynamic>(Entry->Get()) : nullptr;
        if (!Material) { Error = TEXT("Material instance was not found in the scene."); return HDUE_INVALID_ARGUMENT; }
        FLinearColor Current;
        if (!Material->GetVectorParameterValue(FMaterialParameterInfo(TEXT("EmissiveColor")), Current)) {
            Error = TEXT("The cooked material has no emission; prepare/cook current content."); return HDUE_NOT_SUPPORTED;
        }
        FPrepared Item{UTF8_TO_TCHAR(D.material_id), Material, FLinearColor(D.color[0], D.color[1], D.color[2])};
        if (D.texture_file && *D.texture_file) {
            Item.Texture = HdUELoadTextures({FHdueTextureRequest{UTF8_TO_TCHAR(D.texture_file)}})[0];
            if (!Item.Texture) continue; // Reported by the texture status; stay black.
        }
        Prepared.Add(MoveTemp(Item));
    }
    for (const auto& Item : Prepared) {
        Item.Material->SetVectorParameterValue(TEXT("EmissiveColor"), Item.Color);
        if (Item.Texture) Item.Material->SetTextureParameterValue(TEXT("EmissiveTexture"), Item.Texture.Get());
        SyncDoubleSided(Item.Id);
    }
    return HDUE_OK;
}
HdueResult FHdueScene::DescribeMaterials(const HduePreviewBatch& Batch, FString& Error) {
    static const TCHAR* const Slots[HDUE_MAP_COUNT] = {TEXT("BaseColor"), TEXT("Emissive"), TEXT("Specular"), TEXT("Normal"), TEXT("Roughness"), TEXT("Metallic"), TEXT("Opacity")};
    if (Batch.struct_size != sizeof(Batch) || (Batch.material_count && !Batch.materials)) { Error = TEXT("Invalid preview batch."); return HDUE_INVALID_ARGUMENT; }
    TArray<FHdueTextureRequest> Requests;
    for (uint32 I = 0; I < Batch.material_count; ++I) {
        const auto& D = Batch.materials[I];
        if (D.struct_size != sizeof(D) || !D.material_id || (D.flags & ~(HDUE_PREVIEW_VERTEX_COLOR | HDUE_PREVIEW_VERTEX_OPACITY)) || !FMath::IsFinite(D.opacity_threshold)) {
            Error = TEXT("Invalid preview material."); return HDUE_INVALID_ARGUMENT;
        }
        for (uint32 Slot = 0; Slot < HDUE_MAP_COUNT; ++Slot) {
            const auto& T = D.textures[Slot];
            bool Finite = T.color_space <= HDUE_COLOR_SRGB && T.wrap_s <= HDUE_WRAP_CLAMP && T.wrap_t <= HDUE_WRAP_CLAMP && T.channel < 4;
            for (int32 C = 0; C < 4; ++C) Finite &= FMath::IsFinite(T.scale[C]) && FMath::IsFinite(T.bias[C]);
            for (int32 C = 0; C < 6; ++C) Finite &= FMath::IsFinite(T.uv[C]);
            if (!Finite) { Error = FString::Printf(TEXT("Invalid %s texture of %s"), Slots[Slot], UTF8_TO_TCHAR(D.material_id)); return HDUE_INVALID_ARGUMENT; }
            if (T.file && *T.file) Requests.Add({UTF8_TO_TCHAR(T.file), T.color_space, Slot >= HDUE_MAP_ROUGHNESS ? int32(T.channel) : INDEX_NONE});
        }
    }
    const auto Loaded = HdUELoadTextures(Requests);
    int32 Request = 0;
    for (uint32 I = 0; I < Batch.material_count; ++I) {
        const auto& D = Batch.materials[I];
        FPreview Item;
        Item.Parent = D.opacity_threshold > 0 ? TEXT("M_PreviewMapsMasked") : D.translucent ? TEXT("M_PreviewMapsTranslucent") : TEXT("M_PreviewMaps");
        const bool HasOpacity = D.opacity_threshold > 0 || D.translucent;
        const auto Vector = [&](const FString& Name, float X, float Y, float Z, float W) { Item.Vectors.Emplace(FName(Name), FLinearColor(X, Y, Z, W)); };
        for (uint32 Slot = 0; Slot < HDUE_MAP_COUNT; ++Slot) {
            const auto& T = D.textures[Slot]; const FString Name = Slots[Slot];
            UTexture2D* Texture = T.file && *T.file ? Loaded[Request++].Get() : nullptr;
            if (Slot == HDUE_MAP_OPACITY && !HasOpacity) continue;
            // An unreadable normal map would tilt the surface; use the plain one.
            const bool Missing = T.file && *T.file && !Texture;
            const float Sign = Slot == HDUE_MAP_NORMAL ? -1.f : 1.f;   // UE's v points down
            if (Missing && Slot == HDUE_MAP_NORMAL) { Vector(Name + TEXT("Scale"), 0, 0, 0, 0); Vector(Name + TEXT("Bias"), 0, 0, 1, 0); }
            else { Vector(Name + TEXT("Scale"), T.scale[0], T.scale[1] * Sign, T.scale[2], T.scale[3]); Vector(Name + TEXT("Bias"), T.bias[0], T.bias[1] * Sign, T.bias[2], T.bias[3]); }
            if (!Texture) continue;
            Item.Textures.Emplace(FName(Name + TEXT("Texture")), TStrongObjectPtr<UTexture2D>(Texture));
            // The mesh stores 1 - v, and images start at the top row.
            const float* M = T.uv;
            Vector(Name + TEXT("U"), M[0], -M[1], M[2] + M[1], 0);
            Vector(Name + TEXT("V"), -M[3], M[4], 1 - M[5] - M[4], 0);
            // Samplers are shared and repeat; clamp the coordinate itself.
            const float X = .5f / Texture->GetSizeX(), Y = .5f / Texture->GetSizeY();
            const bool S = T.wrap_s == HDUE_WRAP_CLAMP, V = T.wrap_t == HDUE_WRAP_CLAMP;
            Vector(Name + TEXT("Minimum"), S ? X : -1e6f, V ? Y : -1e6f, 0, 0);
            Vector(Name + TEXT("Maximum"), S ? 1 - X : 1e6f, V ? 1 - Y : 1e6f, 0, 0);
        }
        Item.Scalars.Emplace(TEXT("VertexColor"), D.flags & HDUE_PREVIEW_VERTEX_COLOR ? 1.f : 0.f);
        if (HasOpacity) Item.Scalars.Emplace(TEXT("VertexOpacity"), D.flags & HDUE_PREVIEW_VERTEX_OPACITY ? 1.f : 0.f);
        if (D.opacity_threshold > 0) Item.Scalars.Emplace(TEXT("OpacityThreshold"), D.opacity_threshold);
        PendingMaterials.Add(UTF8_TO_TCHAR(D.material_id), MoveTemp(Item));
    }
    return HDUE_OK;
}
HdueResult FHdueScene::GetMaterialStats(const char* Id, HdueMaterialStats& Stats, FString& Error) {
    if (!Id) return HDUE_INVALID_ARGUMENT;
    const auto* Entry = Materials.Find(UTF8_TO_TCHAR(Id));
    const UMaterialInterface* Material = Entry ? Entry->Get() : nullptr;
    const FMaterialResource* Resource = Material ? Material->GetMaterialResource(EShaderPlatform(GMaxRHIShaderPlatform)) : nullptr;
    if (!Resource || !Resource->GetGameThreadShaderMap()) { Error = TEXT("Material shader resource is unavailable."); return HDUE_NOT_SUPPORTED; }
    Stats.substrate_enabled = Substrate::IsSubstrateEnabled();
    Stats.closure_count = Resource->MaterialGetSubstrateClosureCount_GameThread();
    Stats.bytes_per_pixel = Resource->MaterialGetSubstrateUintPerPixel_GameThread() * 4;
    Stats.blend_mode = uint32(Material->GetBlendMode());
    TArray<FMaterialParameterInfo> Info; TArray<FGuid> Guids;
    Material->GetAllScalarParameterInfo(Info, Guids); Stats.scalar_parameters = Info.Num(); Info.Empty(); Guids.Empty();
    Material->GetAllVectorParameterInfo(Info, Guids); Stats.vector_parameters = Info.Num(); Info.Empty(); Guids.Empty();
    Material->GetAllTextureParameterInfo(Info, Guids); Stats.texture_parameters = Info.Num();
    return HDUE_OK;
}
