// The game's world for the viewer (docs/xcx-unreal-bridge.md, "The game's world in the viewer"): an area file that
// tools/xcx_world.py area cut out of xc3_gltf's export of the world map, built into static meshes at run time, or a
// world folder that tools/xcx_world.py cells cut into square cells, streamed around the camera.
#pragma once

#include "CoreMinimal.h"
#include "UObject/GCObject.h"

#include <atomic>

class AActor;
class USceneComponent;
class UStaticMesh;
class UStaticMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UMaterial;
class UTexture2D;
struct FImage;

namespace XcxWorld
{
	// A material record of the area and world files.
	struct FMat
	{
		FString Name, Texture;
		FLinearColor Factor = FLinearColor::White;
		uint8 Alpha = 0;
		float Cutoff = 0.5f;
		bool bTwoSided = false;
	};

	// A mesh record: vertices in the game's space, sections of (material, first index, index count).
	struct FMeshData
	{
		uint8 Kind = 0;           // 0 terrain, 1 prop
		TArray<float> Vertices;   // 8 floats a vertex: position, normal, uv
		TArray<uint32> Indices;
		TArray<FUintVector3> Sections;
	};

	// A placement: a mesh and its 3x4 matrix in the game's space, row by row.
	struct FPlace
	{
		uint32 Mesh = 0;
		float M[12];
	};

	struct FResult
	{
		USceneComponent* Root = nullptr;   // everything of the area hangs from it
		TArray<UObject*> Keep;             // its meshes: keep them referenced as long as it is
		int32 Meshes = 0, Instances = 0, Triangles = 0, Materials = 0, Textures = 0;
		double Seconds = 0;
		FString Error;
	};

	// Builds the area of file Path under Owner's root. Each mesh becomes a static mesh built at run time; a prop mesh
	// gets one instanced component with all its placements, a terrain mesh a plain one. Materials: the game's base
	// colour texture times its factor (Flat null), or with Flat the colours Flat[0] for terrain and Flat[1] for props,
	// in materials FlatMaterial makes (the milestone 4 colours, so the shoreline measure reads it). Needs the editor's
	// mesh, material and texture builders, which the viewer has: it runs as UnrealEditor.exe -game.
	FResult Load(AActor* Owner, const FString& Path, TFunctionRef<UMaterialInterface*(const FLinearColor&)> FlatMaterial,
		const FLinearColor* Flat);

	// The materials of an area or a world, made when first used: one base material per kind made in code (base
	// colour texture times factor; masked ones cut out at their cutoff) and an instance of it per game material. A
	// texture is set on its materials when it arrives (SetImage), so a material can be drawn before its texture.
	class FMaterials : public FGCObject
	{
	public:
		FMaterials(AActor* Owner, TArray<FMat> Mats, TArray<UMaterialInterface*> FlatOf);
		UMaterialInterface* Get(uint32 Index, uint8 Kind);
		int32 TextureOf(uint32 Index) const { return TexOf.IsValidIndex(Index) ? TexOf[Index] : INDEX_NONE; }
		const TArray<FString>& TexturePaths() const { return Paths; }
		bool HasTexture(int32 Tex) const { return Textures.IsValidIndex(Tex) && Textures[Tex]; }
		UTexture2D* SetImage(int32 Tex, FImage& Image);   // game thread
		int32 Num() const { return Mats.Num(); }
		bool IsFlat() const { return !FlatOf.IsEmpty(); }

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		virtual FString GetReferencerName() const override { return TEXT("XcxWorld::FMaterials"); }

	private:
		AActor* Owner;
		TArray<FMat> Mats;
		TArray<int32> TexOf;   // per material, its texture's index in Paths, or INDEX_NONE
		TArray<FString> Paths;
		TArray<TObjectPtr<UTexture2D>> Textures;
		TArray<TObjectPtr<UMaterialInstanceDynamic>> Instances;
		TArray<TObjectPtr<UMaterialInterface>> FlatOf;
		TMap<FString, TObjectPtr<UMaterial>> Bases;
	};

	// A world folder streamed in cells around a point: the cells reaching within Radius of it are asked for, nearest
	// first; cells further than Radius plus a cell's size are dropped, the farthest first, MaxDrops a tick. A worker
	// reads a cell, the prop meshes it places that no worker has read yet and their textures; the game thread then
	// builds them, the nearest cell first, a step at a time (a texture, a prop mesh, one of the cell's meshes, one
	// instanced component) for at most Budget seconds a tick, at least one step, or CatchUpBudget while a cell within
	// CatchUpRange is not drawn yet. Prop meshes, materials and textures stay once made; a cell's own meshes and its
	// components go with it.
	class FStream : public FGCObject
	{
	public:
		~FStream();
		// Reads the folder's index; false and Error on a bad folder.
		bool Open(AActor* Owner, USceneComponent* Root, const FString& Dir, const FLinearColor* Flat,
			TFunctionRef<UMaterialInterface*(const FLinearColor&)> FlatMaterial, FString& Error);
		// X, Z: the point, in the game's metres.
		void Tick(double X, double Z);
		// Waits for the workers and writes the log.
		void Stop();

		double Radius = 1500;      // metres
		double Budget = 0.004;     // seconds of building a tick
		double CatchUpRange = 300;     // metres: while a cell this near is not drawn yet (after a map jump),
		double CatchUpBudget = 0.030;  // seconds of building a tick
		int32 MaxInFlight = 8;     // cells being read at once
		int32 MaxDrops = 1;        // cells dropped a tick: dropping thirty at once after a jump took 111 ms
		FString LogPath;           // CSV: a line per cell loaded or dropped and per tick that built something

		int32 Loaded = 0, Dropped = 0, MostLive = 0, PropsBuilt = 0, TexturesMade = 0;
		double SlowestTick = 0, TotalBuild = 0, SlowestCell = 0;
		double SlowestStep[4] = {0, 0, 0, 0};   // a texture, a prop mesh, a cell's mesh, a component
		double SlowestDrop = 0;
		FString Summary() const;
		int32 NumCells() const { return Cells.Num(); }

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		virtual FString GetReferencerName() const override { return TEXT("XcxWorld::FStream"); }

	private:
		struct FCellInfo
		{
			int32 I = 0, J = 0;
			uint64 Offset = 0;
			uint32 Size = 0, Places = 0;
		};
		struct FRead   // what a worker read for one cell
		{
			int32 Cell = 0;
			double Requested = 0;
			TArray<FMeshData> Meshes;
			TArray<FPlace> Places;
			TArray<TPair<uint32, FMeshData>> NewProps;
			TArray<TPair<int32, TSharedPtr<FImage>>> NewImages;
			FString Error;
			// game thread, while building
			int32 Step = 0;
			TArray<TObjectPtr<UStaticMesh>> Built;
			bool bPlacing = false;   // its terrain is in the world; its props follow, a prop mesh a step
			TArray<TPair<uint32, TArray<FTransform>>> Groups;
			int32 NextGroup = 0;
		};
		struct FLive   // a cell in the world
		{
			TArray<TObjectPtr<UStaticMesh>> Meshes;
			TArray<TObjectPtr<UStaticMeshComponent>> Components;
		};
		// Cancelled: dropped while being read; asked for again only once that read has come back
		enum class EState : uint8 { None, Reading, Cancelled, Live };

		struct FShared   // what the workers read, kept alive by them as long as they run
		{
			FString Dir;
			TArray<uint64> PropOffset;
			TArray<uint32> PropSize;
			TArray<FString> TexturePaths;
			TArray<int32> MatTexture;            // per material, its texture or INDEX_NONE
			bool bFlat = false;                  // no textures to read
			TUniquePtr<std::atomic<uint8>[]> PropClaimed, TexClaimed;   // set by the worker that reads it
			FCriticalSection Lock;
			TArray<TSharedPtr<FRead>> Done;
			std::atomic<int32> InFlight{0};
			std::atomic<bool> bStopping{false};
		};

		AActor* Owner = nullptr;
		USceneComponent* Root = nullptr;
		float CellSize = 500;
		TArray<FCellInfo> Cells;
		TArray<EState> State;
		TArray<TObjectPtr<UStaticMesh>> Props;    // built prop meshes, by index
		TSharedPtr<FMaterials> Mats;
		TSharedPtr<FShared, ESPMode::ThreadSafe> Shared;
		TArray<TSharedPtr<FRead>> Building;       // read, being built on the game thread, in order
		TMap<int32, FLive> Live;
		double T0 = 0;
		TArray<FString> LogLines;

		void Request(int32 Cell);
		bool BuildStep(FRead& R);   // one step; true when the cell is done
		void Drop(int32 Cell);
	};
}
