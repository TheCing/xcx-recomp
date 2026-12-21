// The game's sea surface for the viewer's shoreline sample (docs/xcx-unreal-bridge.md, "The sea in the viewer").
#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
class UTexture;

namespace XcxSea
{
	struct FResult
	{
		UMaterialInterface* Material = nullptr;
		TArray<UTexture*> Textures;   // the material's textures: keep them referenced as long as it is
		FLinearColor Deep;            // the colour of the dark mesh under the surface
		FString Error;
	};

	// Builds the sea's material from a folder made by tools/xcx_shoreline.py sea (sea.json and the PNG files xc3_tex
	// made of its textures). Needs the editor's material and texture compilers, which the viewer has: it runs as
	// UnrealEditor.exe -game.
	FResult Build(UObject* Outer, const FString& Dir);
}
