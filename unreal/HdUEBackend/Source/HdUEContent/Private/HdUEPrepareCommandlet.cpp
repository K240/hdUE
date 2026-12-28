#include "HdUEPrepareCommandlet.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/DirectionalLight.h"
#include "Components/StaticMeshComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "FileHelpers.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionSubtract.h"
#include "Materials/MaterialExpressionDivide.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionPathTracingQualitySwitch.h"
#include "Materials/MaterialExpressionSubstrate.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionDotProduct.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionPerInstanceCustomData.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Misc/PackageName.h"
#include "UObject/SavePackage.h"
#include "StaticMeshCompiler.h"
#include "Misc/Paths.h"
#include "EngineUtils.h"

namespace {
bool SaveAsset(UObject* Asset) {
    UPackage* Package = Asset->GetOutermost();
    FSavePackageArgs Args;
    Args.TopLevelFlags = RF_Public | RF_Standalone;
    const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
    FAssetRegistryModule::AssetCreated(Asset);
    return UPackage::SavePackage(Package, Asset, *File, Args);
}
UMaterial* CreatePBR(const TCHAR* Name, FLinearColor Color, float Metal, float Roughness, bool Translucent = false, bool DoubleSided = false) {
    const FString Path = FString(TEXT("/Game/HdUE/")) + Name;
    UPackage* Package = CreatePackage(*Path);
    auto* Material = LoadObject<UMaterial>(nullptr, *(Path + TEXT(".") + Name), nullptr, LOAD_NoWarn);
    // Rebuild content prepared before the current graph.
    bool Emits = false, KeepsSpecular = !Translucent;
    if (Material) for (const auto& Expression : Material->GetExpressionCollection().Expressions) {
        if (const auto* Vector = Cast<UMaterialExpressionVectorParameter>(Expression)) Emits |= Vector->ParameterName == TEXT("EmissiveColor");
        KeepsSpecular |= Cast<UMaterialExpressionSaturate>(Expression) != nullptr;
    }
    if (Material && Emits && KeepsSpecular && Material->bUsedWithInstancedStaticMeshes && bool(Material->TwoSided) == DoubleSided && Material->HasSubstrateFrontMaterialConnected() &&
        (!Translucent || Material->GetBlendMode() == BLEND_TranslucentGreyTransmittance)) return Material;
    if (!Material) Material = NewObject<UMaterial>(Package, Name, RF_Public | RF_Standalone);
    Material->PreEditChange(nullptr);
    Material->GetExpressionCollection().Empty();
    auto* Base = NewObject<UMaterialExpressionVectorParameter>(Material);
    Base->ParameterName = TEXT("BaseColor"); Base->DefaultValue = Color;
    auto* Metallic = NewObject<UMaterialExpressionScalarParameter>(Material);
    Metallic->ParameterName = TEXT("Metallic"); Metallic->DefaultValue = Metal;
    auto* Rough = NewObject<UMaterialExpressionScalarParameter>(Material);
    Rough->ParameterName = TEXT("Roughness"); Rough->DefaultValue = Roughness;
    auto* Texture = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material);
    Texture->ParameterName = TEXT("BaseColorTexture");
    Texture->Texture = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
    auto* Multiply = NewObject<UMaterialExpressionMultiply>(Material);
    Multiply->A.Connect(0, Base); Multiply->B.Connect(0, Texture);
    auto* Conversion = NewObject<UMaterialExpressionSubstrateMetalnessToDiffuseAlbedoF0>(Material);
    Conversion->BaseColor.Connect(0, Multiply);
    Conversion->Metallic.Connect(0, Metallic);
    auto* Slab = NewObject<UMaterialExpressionSubstrateSlabBSDF>(Material);
    Slab->DiffuseAlbedo.Connect(0, Conversion);
    Slab->F0.Connect(1, Conversion);
    Slab->Roughness.Connect(0, Rough);
    auto* Emissive = NewObject<UMaterialExpressionVectorParameter>(Material);
    Emissive->ParameterName = TEXT("EmissiveColor"); Emissive->DefaultValue = FLinearColor::Black;
    auto* EmissiveTexture = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material);
    EmissiveTexture->ParameterName = TEXT("EmissiveTexture");
    EmissiveTexture->Texture = Texture->Texture;
    auto* Emission = NewObject<UMaterialExpressionMultiply>(Material);
    Emission->A.Connect(0, Emissive); Emission->B.Connect(0, EmissiveTexture);
    Slab->EmissiveColor.Connect(0, Emission);
    const TArray<UMaterialExpression*> Expressions = { Base, Metallic, Rough, Texture, Multiply, Conversion, Emissive, EmissiveTexture, Emission, Slab };
    for (UMaterialExpression* Expression : Expressions)
        Material->GetExpressionCollection().AddExpression(Expression);
    auto* Data = Material->GetEditorOnlyData();
    Data->BaseColor.Expression = nullptr;
    Data->Metallic.Expression = nullptr;
    Data->Roughness.Expression = nullptr;
    Data->FrontMaterial.Connect(0, Slab);
    if (Translucent) {
        // Opacity is coverage, with no fabricated glass IOR or absorption.
        auto* Opacity = NewObject<UMaterialExpressionScalarParameter>(Material);
        Opacity->ParameterName = TEXT("Opacity"); Opacity->DefaultValue = 1.f;
        auto* Weight = NewObject<UMaterialExpressionSubstrateWeight>(Material);
        Weight->A.Connect(0, Slab); Weight->Weight.Connect(0, Opacity);
        // UsdPreviewSurface's default "transparent" opacity mode does not fade
        // the specular lobe, but coverage does. Divide F0 by coverage to cancel
        // it. The floor keeps fully transparent surfaces invisible.
        auto* Floor = NewObject<UMaterialExpressionMax>(Material);
        Floor->A.Connect(0, Opacity); Floor->ConstB = .02f;
        auto* Specular = NewObject<UMaterialExpressionDivide>(Material);
        Specular->A.Connect(1, Conversion); Specular->B.Connect(0, Floor);
        auto* Limit = NewObject<UMaterialExpressionSaturate>(Material);
        Limit->Input.Connect(0, Specular);
        Slab->F0.Connect(0, Limit);
        for (UMaterialExpression* Expression : TArray<UMaterialExpression*>{Floor, Specular, Limit})
            Material->GetExpressionCollection().AddExpression(Expression);
        Material->GetExpressionCollection().AddExpression(Opacity);
        Material->GetExpressionCollection().AddExpression(Weight);
        Data->FrontMaterial.Connect(0, Weight);
        Material->BlendMode = BLEND_TranslucentGreyTransmittance;
        Material->TranslucencyLightingMode = TLM_SurfacePerPixelLighting;
    }
    Material->TwoSided = DoubleSided;
    Material->bUsedWithInstancedStaticMeshes = true;
    Material->PostEditChange();
    return SaveAsset(Material) ? Material : nullptr;
}
// Every UsdPreviewSurface input as value = texture * Scale + Bias. A white
// texture makes Scale the constant. Raise the version after changing the graph.
UMaterial* CreateMaps(const FString& Name, EBlendMode Blend, bool DoubleSided) {
    static const TCHAR* Version = TEXT("HdUE maps 1");
    const FString Path = TEXT("/Game/HdUE/") + Name;
    UPackage* Package = CreatePackage(*Path);
    auto* Material = LoadObject<UMaterial>(nullptr, *(Path + TEXT(".") + Name), nullptr, LOAD_NoWarn);
    if (Material) for (const auto& Expression : Material->GetExpressionCollection().Expressions)
        if (Expression && Expression->Desc == Version) return Material;
    if (!Material) Material = NewObject<UMaterial>(Package, *Name, RF_Public | RF_Standalone);
    Material->PreEditChange(nullptr);
    Material->GetExpressionCollection().Empty();
    const auto Add = [&](auto* Expression) { Material->GetExpressionCollection().AddExpression(Expression); return Expression; };
    const auto Vector = [&](const FString& Parameter, FLinearColor Value) {
        auto* E = Add(NewObject<UMaterialExpressionVectorParameter>(Material)); E->ParameterName = FName(Parameter); E->DefaultValue = Value; return E;
    };
    const auto Scalar = [&](const FString& Parameter, float Value) {
        auto* E = Add(NewObject<UMaterialExpressionScalarParameter>(Material)); E->ParameterName = FName(Parameter); E->DefaultValue = Value; return E;
    };
    const auto Multiply = [&](UMaterialExpression* A, UMaterialExpression* B) { auto* E = Add(NewObject<UMaterialExpressionMultiply>(Material)); E->A.Connect(0, A); E->B.Connect(0, B); return E; };
    const auto Sum = [&](UMaterialExpression* A, UMaterialExpression* B) { auto* E = Add(NewObject<UMaterialExpressionAdd>(Material)); E->A.Connect(0, A); E->B.Connect(0, B); return E; };
    const auto Append = [&](UMaterialExpression* A, UMaterialExpression* B) { auto* E = Add(NewObject<UMaterialExpressionAppendVector>(Material)); E->A.Connect(0, A); E->B.Connect(0, B); return E; };
    const auto Mask = [&](UMaterialExpression* A, int32 Channels) { auto* E = Add(NewObject<UMaterialExpressionComponentMask>(Material)); E->Input.Connect(0, A); E->R = Channels > 0; E->G = Channels > 1; E->B = E->A = false; return E; };
    const auto Dot = [&](UMaterialExpression* A, UMaterialExpression* B) { auto* E = Add(NewObject<UMaterialExpressionDotProduct>(Material)); E->A.Connect(0, A); E->B.Connect(0, B); return E; };
    auto* One = Add(NewObject<UMaterialExpressionConstant>(Material)); One->R = 1; One->Desc = Version;
    auto* Coordinate = Append(Add(NewObject<UMaterialExpressionTextureCoordinate>(Material)), One);
    const auto Slot = [&](const FString& Prefix, bool Single, FLinearColor Scale, FLinearColor Bias) -> UMaterialExpression* {
        auto* UV = Append(Dot(Coordinate, Vector(Prefix + TEXT("U"), FLinearColor(1, 0, 0))), Dot(Coordinate, Vector(Prefix + TEXT("V"), FLinearColor(0, 1, 0))));
        auto* Low = Add(NewObject<UMaterialExpressionMax>(Material)); Low->A.Connect(0, UV); Low->B.Connect(0, Mask(Vector(Prefix + TEXT("Minimum"), FLinearColor(-1e6f, -1e6f, 0)), 2));
        auto* High = Add(NewObject<UMaterialExpressionMin>(Material)); High->A.Connect(0, Low); High->B.Connect(0, Mask(Vector(Prefix + TEXT("Maximum"), FLinearColor(1e6f, 1e6f, 0)), 2));
        auto* Texture = Add(NewObject<UMaterialExpressionTextureSampleParameter2D>(Material));
        Texture->ParameterName = FName(Prefix + TEXT("Texture")); Texture->Coordinates.Connect(0, High);
        Texture->Texture = LoadObject<UTexture>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
        Texture->SamplerType = SAMPLERTYPE_Color; Texture->SamplerSource = SSM_Wrap_WorldGroupSettings;
        auto* S = Vector(Prefix + TEXT("Scale"), Scale); auto* B = Vector(Prefix + TEXT("Bias"), Bias);
        if (!Single) return Sum(Multiply(Texture, S), B);
        return Sum(Multiply(Mask(Texture, 1), Mask(S, 1)), Mask(B, 1));
    };
    const FLinearColor White(1, 1, 1, 1), Black(0, 0, 0, 0);
    // Vertex colors hold square roots. Instances multiply their own color.
    auto* Vertex = Add(NewObject<UMaterialExpressionVertexColor>(Material));
    auto* Instance = Add(NewObject<UMaterialExpressionPerInstanceCustomData3Vector>(Material)); Instance->ConstDefaultValue = FLinearColor::White; Instance->DataIndex = 0;
    auto* Tint = Add(NewObject<UMaterialExpressionLinearInterpolate>(Material)); Tint->ConstA = 1;
    Tint->B.Connect(0, Multiply(Multiply(Vertex, Vertex), Instance)); Tint->Alpha.Connect(0, Scalar(TEXT("VertexColor"), 0));
    auto* Base = Multiply(Slot(TEXT("BaseColor"), false, FLinearColor(.18f, .18f, .18f), Black), Tint);
    auto* Metallic = Add(NewObject<UMaterialExpressionSaturate>(Material)); Metallic->Input.Connect(0, Slot(TEXT("Metallic"), true, Black, Black));
    auto* Rough = Add(NewObject<UMaterialExpressionSaturate>(Material)); Rough->Input.Connect(0, Slot(TEXT("Roughness"), true, FLinearColor(.5f, 0, 0), Black));
    auto* Diffuse = Add(NewObject<UMaterialExpressionLinearInterpolate>(Material)); Diffuse->A.Connect(0, Base); Diffuse->ConstB = 0; Diffuse->Alpha.Connect(0, Metallic);
    auto* F0 = Add(NewObject<UMaterialExpressionLinearInterpolate>(Material));
    F0->A.Connect(0, Slot(TEXT("Specular"), false, FLinearColor(.04f, .04f, .04f), Black)); F0->B.Connect(0, Base); F0->Alpha.Connect(0, Metallic);
    auto* Slab = Add(NewObject<UMaterialExpressionSubstrateSlabBSDF>(Material));
    Slab->DiffuseAlbedo.Connect(0, Diffuse); Slab->F0.Connect(0, F0); Slab->Roughness.Connect(0, Rough);
    Slab->Normal.Connect(0, Slot(TEXT("Normal"), false, Black, FLinearColor(0, 0, 1)));
    Slab->EmissiveColor.Connect(0, Slot(TEXT("Emissive"), false, Black, Black));
    auto* Data = Material->GetEditorOnlyData();
    Data->BaseColor.Expression = nullptr; Data->Metallic.Expression = nullptr; Data->Roughness.Expression = nullptr;
    Data->FrontMaterial.Connect(0, Slab);
    if (Blend != BLEND_Opaque) {
        auto* Faded = Add(NewObject<UMaterialExpressionLinearInterpolate>(Material)); Faded->ConstA = 1; Faded->B.Connect(4, Vertex); Faded->Alpha.Connect(0, Scalar(TEXT("VertexOpacity"), 0));
        auto* Opacity = Add(NewObject<UMaterialExpressionSaturate>(Material)); Opacity->Input.Connect(0, Multiply(Slot(TEXT("Opacity"), true, White, Black), Faded));
        if (Blend == BLEND_Masked) {
            // A surface remains where opacity >= threshold.
            auto* Difference = Add(NewObject<UMaterialExpressionSubtract>(Material)); Difference->A.Connect(0, Opacity); Difference->B.Connect(0, Scalar(TEXT("OpacityThreshold"), .5f));
            auto* Shifted = Add(NewObject<UMaterialExpressionAdd>(Material)); Shifted->A.Connect(0, Difference); Shifted->ConstB = .5f;
            Data->OpacityMask.Connect(0, Shifted); Material->OpacityMaskClipValue = .5f;
        } else {
            // As in the translucent preview surface: coverage must not fade
            // the specular lobe of USD's default "transparent" opacity mode.
            auto* Weight = Add(NewObject<UMaterialExpressionSubstrateWeight>(Material)); Weight->A.Connect(0, Slab); Weight->Weight.Connect(0, Opacity);
            auto* Floor = Add(NewObject<UMaterialExpressionMax>(Material)); Floor->A.Connect(0, Opacity); Floor->ConstB = .02f;
            auto* Specular = Add(NewObject<UMaterialExpressionDivide>(Material)); Specular->A.Connect(0, F0); Specular->B.Connect(0, Floor);
            auto* Limit = Add(NewObject<UMaterialExpressionSaturate>(Material)); Limit->Input.Connect(0, Specular); Slab->F0.Connect(0, Limit);
            Data->FrontMaterial.Connect(0, Weight);
            Material->TranslucencyLightingMode = TLM_SurfacePerPixelLighting;
        }
    }
    Material->BlendMode = Blend; Material->TwoSided = DoubleSided;
    Material->bUsedWithInstancedStaticMeshes = true;
    Material->PostEditChange();
    return SaveAsset(Material) ? Material : nullptr;
}
UMaterial* CreateGlass() {
    const FString Path = TEXT("/Game/HdUE/M_Glass");
    UPackage* Package = CreatePackage(*Path);
    auto* Material = LoadObject<UMaterial>(nullptr, TEXT("/Game/HdUE/M_Glass.M_Glass"), nullptr, LOAD_NoWarn);
    if (Material && Material->HasSubstrateFrontMaterialConnected()) {
        for (const auto& Expression : Material->GetExpressionCollection().Expressions)
            if (const auto* Parameter = Cast<UMaterialExpressionScalarParameter>(Expression); Parameter && Parameter->ParameterName == TEXT("F90")) return Material;
    }
    if (!Material) Material = NewObject<UMaterial>(Package, TEXT("M_Glass"), RF_Public | RF_Standalone);
    Material->PreEditChange(nullptr);
    Material->GetExpressionCollection().Empty();
    const auto Scalar = [&](const TCHAR* Name, float Value) {
        auto* Expression = NewObject<UMaterialExpressionScalarParameter>(Material);
        Expression->ParameterName = Name; Expression->DefaultValue = Value;
        Material->GetExpressionCollection().AddExpression(Expression);
        return Expression;
    };
    auto* IOR = Scalar(TEXT("IOR"), 1.5f);
    auto* Roughness = Scalar(TEXT("Roughness"), .04f);
    auto* Distance = Scalar(TEXT("AttenuationDistanceCm"), 1.f);
    auto* Thickness = Scalar(TEXT("SurfaceThicknessCm"), .2f);
    auto* Coverage = Scalar(TEXT("Coverage"), 1.f);
    // Reflectance at grazing angles; 1 is physical. Lower it where the walls of
    // a hollow object, which are shaded without refraction, outline it.
    auto* F90 = Scalar(TEXT("F90"), 1.f);
    auto* Color = NewObject<UMaterialExpressionVectorParameter>(Material);
    Color->ParameterName = TEXT("AttenuationColor"); Color->DefaultValue = FLinearColor(.95f, .98f, .95f);
    auto* MFP = NewObject<UMaterialExpressionSubstrateTransmittanceToMFP>(Material);
    MFP->TransmittanceColor.Connect(0, Color); MFP->Thickness.Connect(0, Distance);
    // UE 5.8.4's thickness stack reads the root's constant, not its expression.
    // Keep that slab at 0.01 cm, scaling MFP so the realtime optical depth is
    // SurfaceThicknessCm / physical MFP. PT must retain unscaled world-space MFP.
    constexpr float RealtimeSlabThicknessCm = .01f;
    auto* ThicknessScale = NewObject<UMaterialExpressionDivide>(Material);
    ThicknessScale->ConstA = RealtimeSlabThicknessCm; ThicknessScale->B.Connect(0, Thickness);
    auto* RealtimeMFP = NewObject<UMaterialExpressionMultiply>(Material);
    RealtimeMFP->A.Connect(0, MFP); RealtimeMFP->B.Connect(0, ThicknessScale);
    auto* SelectedMFP = NewObject<UMaterialExpressionPathTracingQualitySwitch>(Material);
    SelectedMFP->Normal.Connect(0, RealtimeMFP); SelectedMFP->PathTraced.Connect(0, MFP);
    // Fresnel F0 = ((n-1)/(n+1))^2; the same IOR drives ray bending.
    auto* Numerator = NewObject<UMaterialExpressionSubtract>(Material);
    Numerator->A.Connect(0, IOR); Numerator->ConstB = 1;
    auto* Denominator = NewObject<UMaterialExpressionAdd>(Material);
    Denominator->A.Connect(0, IOR); Denominator->ConstB = 1;
    auto* Ratio = NewObject<UMaterialExpressionDivide>(Material);
    Ratio->A.Connect(0, Numerator); Ratio->B.Connect(0, Denominator);
    auto* F0 = NewObject<UMaterialExpressionMultiply>(Material);
    F0->A.Connect(0, Ratio); F0->B.Connect(0, Ratio);
    auto* Black = NewObject<UMaterialExpressionConstant3Vector>(Material);
    Black->Constant = FLinearColor::Black;
    auto* Slab = NewObject<UMaterialExpressionSubstrateSlabBSDF>(Material);
    Slab->DiffuseAlbedo.Connect(0, Black);
    Slab->SubSurfaceType = MSS_SimpleVolume;
    Slab->F0.Connect(0, F0); Slab->F90.Connect(0, F90); Slab->Roughness.Connect(0, Roughness);
    Slab->SSSMFP.Connect(0, SelectedMFP);
    auto* Weight = NewObject<UMaterialExpressionSubstrateWeight>(Material);
    Weight->A.Connect(0, Slab); Weight->Weight.Connect(0, Coverage);
    for (auto* Expression : TArray<UMaterialExpression*>{Color, MFP, ThicknessScale, RealtimeMFP, SelectedMFP, Numerator, Denominator, Ratio, F0, Black, Slab, Weight})
        Material->GetExpressionCollection().AddExpression(Expression);
    auto* Data = Material->GetEditorOnlyData();
    Data->FrontMaterial.Connect(0, Weight);
    Data->Refraction.Connect(0, IOR);
    Data->SurfaceThickness.Expression = nullptr;
    Data->SurfaceThickness.UseConstant = true;
    Data->SurfaceThickness.Constant = RealtimeSlabThicknessCm;
    Material->BlendMode = BLEND_TranslucentColoredTransmittance;
    Material->TranslucencyLightingMode = TLM_SurfacePerPixelLighting;
    Material->RefractionMethod = RM_IndexOfRefraction;
    Material->bIsThinSurface = false;
    Material->TwoSided = true;
    Material->PostEditChange();
    return SaveAsset(Material) ? Material : nullptr;
}
}

UHdUEPrepareCommandlet::UHdUEPrepareCommandlet()
{
    IsClient = false; IsServer = false; IsEditor = true; LogToConsole = true;
}
int32 UHdUEPrepareCommandlet::Main(const FString& Params)
{
    UMaterial* Preview = CreatePBR(TEXT("M_PreviewSurface"), FLinearColor(0.7f, 0.7f, 0.7f), 0, 0.5f);
    UMaterial* Translucent = CreatePBR(TEXT("M_PreviewSurfaceTranslucent"), FLinearColor(0.7f, 0.7f, 0.7f), 0, 0.5f, true);
    UMaterial* PreviewDoubleSided = CreatePBR(TEXT("M_PreviewSurfaceDoubleSided"), FLinearColor(0.7f, 0.7f, 0.7f), 0, 0.5f, false, true);
    UMaterial* TranslucentDoubleSided = CreatePBR(TEXT("M_PreviewSurfaceTranslucentDoubleSided"), FLinearColor(0.7f, 0.7f, 0.7f), 0, 0.5f, true, true);
    for (const bool DoubleSided : {false, true}) {
        const TCHAR* Suffix = DoubleSided ? TEXT("DoubleSided") : TEXT("");
        if (!CreateMaps(FString(TEXT("M_PreviewMaps")) + Suffix, BLEND_Opaque, DoubleSided) ||
            !CreateMaps(FString(TEXT("M_PreviewMapsMasked")) + Suffix, BLEND_Masked, DoubleSided) ||
            !CreateMaps(FString(TEXT("M_PreviewMapsTranslucent")) + Suffix, BLEND_TranslucentGreyTransmittance, DoubleSided)) return 3;
    }
    UMaterial* Glass = CreateGlass();
    UMaterial* Native = CreatePBR(TEXT("M_Native"), FLinearColor(0.05f, 0.15f, 0.8f), 0.6f, 0.15f);
    UMaterial* Red = CreatePBR(TEXT("M_ReferenceRed"), FLinearColor(0.7f, 0.05f, 0.02f), 0.05f, 0.4f);
    UMaterial* Grey = CreatePBR(TEXT("M_ReferenceGrey"), FLinearColor(0.4f, 0.4f, 0.4f), 0.f, 0.7f);
    if (!Preview || !Translucent || !PreviewDoubleSided || !TranslucentDoubleSided || !Glass || !Native || !Red || !Grey) return 3;
    for (auto* Material : {Preview, Native, Red, Grey}) {
        if (!Material->bUsedWithNanite) {
            Material->PreEditChange(nullptr);
            Material->bUsedWithNanite = true;
            Material->PostEditChange();
            if (!SaveAsset(Material)) return 3;
        }
    }
    UPackage* MeshPackage = CreatePackage(TEXT("/Game/HdUE/SM_Nanite"));
    auto* NativeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/HdUE/SM_Nanite.SM_Nanite"), nullptr, LOAD_NoWarn);
    if (!NativeMesh) NativeMesh = DuplicateObject<UStaticMesh>(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")), MeshPackage, TEXT("SM_Nanite"));
    NativeMesh->SetFlags(RF_Public | RF_Standalone);
    NativeMesh->GetNaniteSettings().bEnabled = true;
    NativeMesh->bAllowCPUAccess = true;
    NativeMesh->NeverStream = true;
    NativeMesh->SetMaterial(0, Native);
    NativeMesh->Build(false);
    FStaticMeshCompilingManager::Get().FinishCompilation({ NativeMesh });
    if (!SaveAsset(NativeMesh)) return 4;
    const FString MapFile = FPackageName::LongPackageNameToFilename(TEXT("/Game/HdUETest"), FPackageName::GetMapPackageExtension());
    UWorld* World = FPaths::FileExists(MapFile) ? UEditorLoadingAndSavingUtils::LoadMap(MapFile) : UEditorLoadingAndSavingUtils::NewBlankMap(false);
    if (!World) return 1;
    TArray<AActor*> OldActors;
    for (TActorIterator<AActor> It(World); It; ++It) if (It->IsA<AStaticMeshActor>() || It->IsA<ADirectionalLight>()) OldActors.Add(*It);
    for (auto* Actor : OldActors) World->DestroyActor(Actor);
    auto* Cube = World->SpawnActor<AStaticMeshActor>(FVector(0, 0, 50), FRotator::ZeroRotator);
    Cube->GetStaticMeshComponent()->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Cube->GetStaticMeshComponent()->SetMaterial(0, Red);
    auto* Ground = World->SpawnActor<AStaticMeshActor>(FVector(0, 0, -5), FRotator::ZeroRotator);
    Ground->GetStaticMeshComponent()->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
    Ground->GetStaticMeshComponent()->SetMaterial(0, Grey);
    Ground->SetActorScale3D(FVector(12, 12, 0.1));
    auto* Light = World->SpawnActor<ADirectionalLight>(FVector::ZeroVector, FRotator(-45, 60, 0));
    // ADirectionalLight's CDO has a -46 degree root rotation. Set the final
    // transform explicitly instead of composing a spawn rotation with it.
    Light->SetActorRotation(FRotator(-45, 60, 0));
    Light->GetLightComponent()->SetMobility(EComponentMobility::Movable);
    Light->GetLightComponent()->SetIntensity(5.0f);
    if (!UEditorLoadingAndSavingUtils::SaveMap(World, TEXT("/Game/HdUETest"))) return 2;
    UE_LOG(LogTemp, Display, TEXT("hdUE test map created at /Game/HdUETest"));
    return 0;
}

