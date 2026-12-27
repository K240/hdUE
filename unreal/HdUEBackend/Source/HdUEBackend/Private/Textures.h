#pragma once
#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "hdue/preview_api.h"
class UTexture2D;
/* One image file as a material needs it. Equal requests share a texture. */
struct FHdueTextureRequest {
    FString File;
    uint32 ColorSpace = HDUE_COLOR_AUTO;
    int32 Channel = INDEX_NONE;   // one channel only, or all of them
    FString Key() const;          // includes the size and time of the file
};
// Game thread. Decodes the missing files in parallel. A null result failed.
TArray<TStrongObjectPtr<UTexture2D>> HdUELoadTextures(const TArray<FHdueTextureRequest>& Requests);
void HdUEConfigureTextures(const HdueTextureOptions& Options);
void HdUETextureStatus(HdueTextureStatus& Status);
