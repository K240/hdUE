#include "Textures.h"
#include "Async/ParallelFor.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Modules/ModuleManager.h"
#include "TextureResource.h"
#include "UObject/Package.h"

namespace {
struct FDecoded { TArray<FImage> Mips; EPixelFormat Format = PF_Unknown; bool SRGB = false; };
// Weak: a texture lives as long as a material uses it.
TMap<FString, TWeakObjectPtr<UTexture2D>> Cache;
HdueTextureOptions Options{sizeof(HdueTextureOptions), 0, 1, 0};
uint32 RequestCount = 0, HitCount = 0, FailedCount = 0;
FString LastFailure;

bool Decode(const FHdueTextureRequest& Request, FDecoded& Out) {
    FImage Image;
    if (!FImageUtils::LoadImage(*Request.File, Image) || Image.SizeX <= 0 || Image.SizeY <= 0) return false;
    const bool Bytes = Image.Format == ERawImageFormat::G8 || Image.Format == ERawImageFormat::BGRA8;
    // UsdUVTexture "auto": eight-bit color is sRGB, everything else is linear.
    const bool SRGB = Request.ColorSpace == HDUE_COLOR_SRGB || (Request.ColorSpace == HDUE_COLOR_AUTO && Image.Format == ERawImageFormat::BGRA8);
    if (Bytes) Image.GammaSpace = SRGB ? EGammaSpace::sRGB : EGammaSpace::Linear;
    else if (SRGB) {
        // No filterable sRGB format has more than eight bits.
        Image.ChangeFormat(ERawImageFormat::RGBA32F, EGammaSpace::Linear);
        for (FLinearColor& C : Image.AsRGBA32F()) for (int32 I = 0; I < 3; ++I) {
            float& V = C.Component(I); V = V <= .04045f ? V / 12.92f : FMath::Pow((V + .055f) / 1.055f, 2.4f);
        }
    }
    if (Request.Channel != INDEX_NONE) {
        const int32 Channel = FMath::Clamp(Request.Channel, 0, 3);
        if (Bytes && !SRGB) {
            if (Image.Format == ERawImageFormat::BGRA8) {
                FImage Single(Image.SizeX, Image.SizeY, ERawImageFormat::G8, EGammaSpace::Linear);
                const auto Source = Image.AsBGRA8(); auto Target = Single.AsG8();
                for (int64 I = 0; I < Target.Num(); ++I) { const FColor& C = Source[I]; Target[I] = Channel == 0 ? C.R : Channel == 1 ? C.G : Channel == 2 ? C.B : C.A; }
                Image = MoveTemp(Single);
            } else if (Channel == 3) FMemory::Memset(Image.RawData.GetData(), 255, Image.RawData.Num());
            Out.Format = PF_G8;
        } else {
            Image.ChangeFormat(ERawImageFormat::RGBA32F, EGammaSpace::Linear);
            FImage Single(Image.SizeX, Image.SizeY, ERawImageFormat::R16F, EGammaSpace::Linear);
            const auto Source = Image.AsRGBA32F(); auto Target = Single.AsR16F();
            for (int64 I = 0; I < Target.Num(); ++I) Target[I] = FFloat16(Source[I].Component(Channel));
            Image = MoveTemp(Single); Out.Format = PF_R16F;
        }
    } else if (Bytes) {
        Image.ChangeFormat(ERawImageFormat::BGRA8, Image.GammaSpace); Out.Format = PF_B8G8R8A8; Out.SRGB = SRGB;
    } else { Image.ChangeFormat(ERawImageFormat::RGBA16F, EGammaSpace::Linear); Out.Format = PF_FloatRGBA; }
    const auto Shrink = [](const FImage& From, int32 X, int32 Y) {
        FImage To(X, Y, From.Format, From.GammaSpace); FImageCore::ResizeImage(From, To); return To;
    };
    if (const int32 Limit = int32(Options.max_resolution); Limit > 0 && FMath::Max(Image.SizeX, Image.SizeY) > Limit) {
        const double Scale = double(Limit) / FMath::Max(Image.SizeX, Image.SizeY);
        Image = Shrink(Image, FMath::Max(1, FMath::RoundToInt(Image.SizeX * Scale)), FMath::Max(1, FMath::RoundToInt(Image.SizeY * Scale)));
    }
    Out.Mips.Add(MoveTemp(Image));
    if (Options.mipmaps) while (FMath::Max(Out.Mips.Last().SizeX, Out.Mips.Last().SizeY) > 1) {
        const FImage& Last = Out.Mips.Last();
        FImage Next = Shrink(Last, FMath::Max(1, Last.SizeX / 2), FMath::Max(1, Last.SizeY / 2));
        Out.Mips.Add(MoveTemp(Next));
    }
    return true;
}
UTexture2D* Create(FDecoded& Decoded) {
    auto* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
    auto* Data = new FTexturePlatformData();
    Data->SizeX = Decoded.Mips[0].SizeX; Data->SizeY = Decoded.Mips[0].SizeY; Data->SetNumSlices(1); Data->PixelFormat = Decoded.Format;
    for (const FImage& Image : Decoded.Mips) {
        auto* Mip = new FTexture2DMipMap(Image.SizeX, Image.SizeY, 1); Data->Mips.Add(Mip);
        Mip->BulkData.Lock(LOCK_READ_WRITE);
        FMemory::Memcpy(Mip->BulkData.Realloc(Image.RawData.Num()), Image.RawData.GetData(), Image.RawData.Num());
        Mip->BulkData.Unlock();
    }
    Texture->SetPlatformData(Data);
    Texture->bNotOfflineProcessed = true; Texture->NeverStream = true; Texture->SRGB = Decoded.SRGB;
    Texture->LODGroup = TEXTUREGROUP_World;
    Texture->UpdateResource();
    return Texture;
}
}
FString FHdueTextureRequest::Key() const {
    const FFileStatData Stat = IFileManager::Get().GetStatData(*File);
    return FString::Printf(TEXT("%s|%lld|%lld|%u|%d|%u|%u"), *File, Stat.FileSize, Stat.ModificationTime.GetTicks(), ColorSpace, Channel,
        Options.max_resolution, Options.mipmaps);
}
TArray<TStrongObjectPtr<UTexture2D>> HdUELoadTextures(const TArray<FHdueTextureRequest>& Requests) {
    TArray<TStrongObjectPtr<UTexture2D>> Result; Result.SetNum(Requests.Num());
    TArray<FString> Keys; TMap<FString, TArray<int32>> Missing;
    for (int32 I = 0; I < Requests.Num(); ++I) {
        Keys.Add(Requests[I].Key()); ++RequestCount;
        if (const auto* Found = Cache.Find(Keys[I]); Found && Found->IsValid()) { Result[I].Reset(Found->Get()); ++HitCount; }
        else { auto& Users = Missing.FindOrAdd(Keys[I]); if (!Users.IsEmpty()) ++HitCount; Users.Add(I); }
    }
    TArray<TArray<int32>> Work; Missing.GenerateValueArray(Work);
    FModuleManager::Get().LoadModuleChecked(TEXT("ImageWrapper"));
    // Bound the decoded images that wait in main memory.
    constexpr int32 Window = 16;
    for (int32 Begin = 0; Begin < Work.Num(); Begin += Window) {
        TArray<FDecoded> Decoded; Decoded.SetNum(FMath::Min(Window, Work.Num() - Begin));
        TArray<bool> Loaded; Loaded.SetNumZeroed(Decoded.Num());
        ParallelFor(Decoded.Num(), [&](int32 I) { Loaded[I] = Decode(Requests[Work[Begin + I][0]], Decoded[I]); }, EParallelForFlags::Unbalanced);
        for (int32 I = 0; I < Decoded.Num(); ++I) {
            const auto& Users = Work[Begin + I];
            if (!Loaded[I]) { ++FailedCount; LastFailure = Requests[Users[0]].File; UE_LOG(LogTemp, Warning, TEXT("hdUE cannot load the image %s"), *LastFailure); continue; }
            auto* Texture = Create(Decoded[I]); Decoded[I].Mips.Empty();
            Cache.Add(Keys[Users[0]], Texture);
            for (const int32 User : Users) Result[User].Reset(Texture);
        }
    }
    return Result;
}
void HdUEConfigureTextures(const HdueTextureOptions& Value) { Options = Value; }
void HdUETextureStatus(HdueTextureStatus& Status) {
    Status = {sizeof(HdueTextureStatus)};
    for (auto It = Cache.CreateIterator(); It; ++It) {
        const auto* Texture = It->Value.Get();
        if (!Texture) { It.RemoveCurrent(); continue; }
        ++Status.textures;
        const auto* Data = Texture->GetPlatformData();
        for (const auto& Mip : Data->Mips) Status.bytes += uint64(Mip.SizeX) * Mip.SizeY * GPixelFormats[Data->PixelFormat].BlockBytes;
    }
    Status.requests = RequestCount; Status.cache_hits = HitCount; Status.failed = FailedCount;
    FCStringAnsi::Strncpy(Status.failure, TCHAR_TO_UTF8(*LastFailure), sizeof(Status.failure));
}
