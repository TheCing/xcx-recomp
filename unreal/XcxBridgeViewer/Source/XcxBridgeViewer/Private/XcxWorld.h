// The game's world for the viewer (docs/xcx-unreal-bridge.md, "The game's world in the viewer"): an area file that
// tools/xcx_world.py area cut out of xc3_gltf's export of the world map, built into static meshes at run time.
#pragma once

#include "CoreMinimal.h"

class AActor;
class USceneComponent;
class UMaterialInterface;

namespace XcxWorld
{
	struct FResult
	{
		USceneComponent* Root = nullptr;   // everything of the area hangs from it
		TArray<UObject*> Keep;             // meshes, materials and textures: keep them referenced as long as it is
		int32 Meshes = 0, Instances = 0, Triangles = 0, Materials = 0, Textures = 0;
		double Seconds = 0;
		FString Error;
	};

	// Builds the area of file Path under Owner's root. Each mesh becomes a static mesh built at run time; a prop mesh
	// gets one instanced component with all its placements, a terrain mesh a plain one. Materials: the game's base
	// colour texture times its factor (Flat null), or with Flat the colours Flat[0] for terrain and Flat[1] for props,
	// in materials FlatMaterial makes (the milestone 4 colours, so the shoreline measure reads it). Needs the editor's mesh, material
	// and texture builders, which the viewer has: it runs as UnrealEditor.exe -game.
	FResult Load(AActor* Owner, const FString& Path, TFunctionRef<UMaterialInterface*(const FLinearColor&)> FlatMaterial,
		const FLinearColor* Flat);
}
