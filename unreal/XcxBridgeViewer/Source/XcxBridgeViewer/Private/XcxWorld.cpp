#include "XcxWorld.h"

#include "XcxBridgeSample.h"

#include "Async/Async.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformFileManager.h"
#include "ImageUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "StaticMeshAttributes.h"
#include "TextureCompiler.h"

using namespace XcxBridge;
using namespace XcxWorld;

namespace
{
	struct FReader
	{
		const TArray<uint8>& B;
		int64 O = 0;
		bool bBad = false;
		template <typename T> T Get()
		{
			T V{};
			if (O + (int64)sizeof(T) > B.Num()) { bBad = true; return V; }
			FMemory::Memcpy(&V, B.GetData() + O, sizeof(T));
			O += sizeof(T);
			return V;
		}
		const uint8* Take(int64 N)
		{
			if (N < 0 || O + N > B.Num()) { bBad = true; return nullptr; }
			const uint8* P = B.GetData() + O;
			O += N;
			return P;
		}
		FString Text()
		{
			const uint16 N = Get<uint16>();
			const uint8* P = Take(N);
			return P ? FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(P), N)) : FString();
		}
	};

	FMat ReadMat(FReader& In)
	{
		FMat M;
		M.Name = In.Text();
		const float F0 = In.Get<float>(), F1 = In.Get<float>(), F2 = In.Get<float>(), F3 = In.Get<float>();
		M.Factor = FLinearColor(F0, F1, F2, F3);
		M.Texture = In.Text();
		M.Alpha = In.Get<uint8>();
		M.Cutoff = In.Get<float>();
		M.bTwoSided = In.Get<uint8>() != 0;
		return M;
	}

	bool ReadMesh(FReader& In, FMeshData& M)
	{
		M.Kind = In.Get<uint8>();
		const uint32 NV = In.Get<uint32>();
		const uint8* V = In.Take((int64)NV * 32);
		const uint32 NI = In.Get<uint32>();
		const uint8* I = In.Take((int64)NI * 4);
		const uint32 NS = In.Get<uint32>();
		if (In.bBad || NS > 100000) return false;
		M.Vertices.SetNumUninitialized(NV * 8);
		FMemory::Memcpy(M.Vertices.GetData(), V, (SIZE_T)NV * 32);
		M.Indices.SetNumUninitialized(NI);
		FMemory::Memcpy(M.Indices.GetData(), I, (SIZE_T)NI * 4);
		for (uint32 S = 0; S < NS; S++)
		{
			const uint32 A = In.Get<uint32>(), B = In.Get<uint32>(), C = In.Get<uint32>();
			M.Sections.Add(FUintVector3(A, B, C));
		}
		return !In.bBad;
	}

	void ReadPlace(FReader& In, FPlace& P)
	{
		P.Mesh = In.Get<uint32>();
		for (float& F : P.M) F = In.Get<float>();
	}

	// The game's space to Unreal's (XcxBridgeSample.h).
	FVector Dir(const float* V) { return ToUnrealDir(FVector3f(V[0], V[1], V[2])); }

	FTransform Placement(const float M[12])
	{
		// The image of each of Unreal's axes is the game's matrix column of the game axis it came from, carried over:
		// Unreal x is game z, Unreal y is game -x, Unreal z is game y. The matrix is 3x4, row by row.
		const float Gx[3] = {M[0], M[4], M[8]}, Gy[3] = {M[1], M[5], M[9]}, Gz[3] = {M[2], M[6], M[10]};
		const FVector Cx = Dir(Gz), Cy = -Dir(Gx), Cz = Dir(Gy);
		FMatrix U = FMatrix::Identity;
		U.SetAxes(&Cx, &Cy, &Cz, nullptr);
		U.SetOrigin(ToUnreal(FVector3f(M[3], M[7], M[11])));
		return FTransform(U);
	}

	// A static mesh of one mesh record, its sections drawn with Mats.
	UStaticMesh* BuildMesh(UObject* Outer, const FMeshData& D, FMaterials& Mats, int32* Triangles = nullptr)
	{
		FMeshDescription Desc;
		FStaticMeshAttributes Attr(Desc);
		Attr.Register();
		TVertexAttributesRef<FVector3f> Pos = Attr.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> Nrm = Attr.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector2f> Uv = Attr.GetVertexInstanceUVs();
		TPolygonGroupAttributesRef<FName> Slot = Attr.GetPolygonGroupMaterialSlotNames();
		const int32 NV = D.Vertices.Num() / 8, NI = D.Indices.Num();
		Desc.ReserveNewVertices(NV);
		Desc.ReserveNewVertexInstances(NV);
		Desc.ReserveNewTriangles(NI / 3);
		for (int32 K = 0; K < NV; K++)
		{
			const float* P = D.Vertices.GetData() + 8 * K;
			const FVertexID Vid = Desc.CreateVertex();
			Pos[Vid] = FVector3f(ToUnreal(FVector3f(P[0], P[1], P[2])));
			const FVertexInstanceID Iid = Desc.CreateVertexInstance(Vid);
			Nrm[Iid] = FVector3f(Dir(P + 3).GetSafeNormal());
			Uv.Set(Iid, 0, FVector2f(P[6], P[7]));
		}
		UStaticMesh* Mesh = NewObject<UStaticMesh>(Outer, NAME_None, RF_Transient);
		for (int32 S = 0; S < D.Sections.Num(); S++)
		{
			const FPolygonGroupID G = Desc.CreatePolygonGroup();
			const FName SlotName(*FString::Printf(TEXT("S%d"), S));
			Slot[G] = SlotName;
			Mesh->GetStaticMaterials().Add(FStaticMaterial(Mats.Get(D.Sections[S].X, D.Kind), SlotName));
			const uint32 First = D.Sections[S].Y, End = First + D.Sections[S].Z;
			for (uint32 T = First; T + 2 < End && T + 2 < (uint32)NI; T += 3)
			{
				const uint32 A = D.Indices[T], B = D.Indices[T + 1], C = D.Indices[T + 2];
				if (A >= (uint32)NV || B >= (uint32)NV || C >= (uint32)NV) continue;
				// glTF's order as it is: the mirror into Unreal's left-handed space turns glTF's counter-clockwise
				// front faces into the clockwise ones Unreal draws (seen in the viewer: the swapped order culled the
				// ground)
				Desc.CreateTriangle(G, {FVertexInstanceID(A), FVertexInstanceID(B), FVertexInstanceID(C)});
				if (Triangles) (*Triangles)++;
			}
		}
		UStaticMesh::FBuildMeshDescriptionsParams Params;
		Params.bBuildSimpleCollision = false;
		Params.bFastBuild = true;
		Params.bAllowCpuAccess = false;
		Mesh->BuildFromMeshDescriptions({&Desc}, Params);
		return Mesh;
	}

	UStaticMeshComponent* AddComponent(AActor* Owner, USceneComponent* Root, UStaticMesh* Mesh, const TArray<FTransform>& At,
		bool bInstanced)
	{
		UStaticMeshComponent* C;
		if (bInstanced)
		{
			UHierarchicalInstancedStaticMeshComponent* H = NewObject<UHierarchicalInstancedStaticMeshComponent>(Owner);
			H->SetStaticMesh(Mesh);
			H->SetupAttachment(Root);
			H->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			H->SetHiddenInGame(Root->bHiddenInGame);
			H->RegisterComponent();
			H->AddInstances(At, false, true);
			C = H;
		}
		else
		{
			C = NewObject<UStaticMeshComponent>(Owner);
			C->SetStaticMesh(Mesh);
			C->SetupAttachment(Root);
			C->SetWorldTransform(At.IsEmpty() ? FTransform::Identity : At[0]);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetHiddenInGame(Root->bHiddenInGame);
			C->RegisterComponent();
		}
		return C;
	}

	// One base material per kind: base colour = the texture times the factor; masked ones cut out where the texture's
	// alpha times the factor's is under the cutoff (a cutoff is not a material parameter in Unreal, so each cutoff
	// used gets its own material).
	UMaterial* BaseMaterial(UObject* Outer, bool bMasked, bool bTwoSided, float Cutoff)
	{
		UMaterial* Mat = NewObject<UMaterial>(Outer, NAME_None, RF_Transient);
		auto* Tex = NewObject<UMaterialExpressionTextureSampleParameter2D>(Mat);
		Tex->ParameterName = TEXT("Base");
		Tex->Texture = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
		auto* Factor = NewObject<UMaterialExpressionVectorParameter>(Mat);
		Factor->ParameterName = TEXT("Factor");
		Factor->DefaultValue = FLinearColor::White;
		auto* Mul = NewObject<UMaterialExpressionMultiply>(Mat);
		Mul->A.Connect(0, Tex);
		Mul->B.Connect(0, Factor);
		auto* Rgb = NewObject<UMaterialExpressionComponentMask>(Mat);
		Rgb->R = Rgb->G = Rgb->B = true;
		Rgb->Input.Connect(0, Mul);
		for (UMaterialExpression* E : TArray<UMaterialExpression*>{Tex, Factor, Mul, Rgb})
			Mat->GetExpressionCollection().AddExpression(E);
		Mat->GetEditorOnlyData()->BaseColor.Connect(0, Rgb);
		if (bMasked)
		{
			auto* A = NewObject<UMaterialExpressionComponentMask>(Mat);
			A->A = true;
			A->Input.Connect(0, Mul);
			Mat->GetExpressionCollection().AddExpression(A);
			Mat->BlendMode = BLEND_Masked;
			Mat->OpacityMaskClipValue = Cutoff;
			Mat->GetEditorOnlyData()->OpacityMask.Connect(0, A);
		}
		Mat->TwoSided = bTwoSided;
		// Set the usage flag itself: SetMaterialUsage refuses outside the editor proper (UnrealEditor -game), and a
		// material without it draws as the engine's default on instanced meshes.
		Mat->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
		Mat->PreEditChange(nullptr);
		Mat->PostEditChange();
		return Mat;
	}
}

// ------------------------------------------------------------------ materials

FMaterials::FMaterials(AActor* InOwner, TArray<FMat> InMats, TArray<UMaterialInterface*> InFlat)
	: Owner(InOwner), Mats(MoveTemp(InMats))
{
	for (UMaterialInterface* M : InFlat) FlatOf.Add(M);
	TMap<FString, int32> Seen;
	for (const FMat& M : Mats)
	{
		int32 T = INDEX_NONE;
		if (!M.Texture.IsEmpty())
		{
			if (const int32* Found = Seen.Find(M.Texture))
				T = *Found;
			else
				T = Seen.Add(M.Texture, Paths.Add(M.Texture));
		}
		TexOf.Add(T);
	}
	Textures.SetNum(Paths.Num());
	Instances.SetNum(Mats.Num());
}

UMaterialInterface* FMaterials::Get(uint32 Index, uint8 Kind)
{
	if (!FlatOf.IsEmpty()) return FlatOf[Kind ? 1 : 0];
	if (!Mats.IsValidIndex(Index)) return nullptr;
	if (!Instances[Index])
	{
		const FMat& M = Mats[Index];
		const bool bMasked = M.Alpha == 1;
		const FString Key = FString::Printf(TEXT("%d%d%.3f"), bMasked, M.bTwoSided, bMasked ? M.Cutoff : 0.f);
		TObjectPtr<UMaterial>& Base = Bases.FindOrAdd(Key);
		if (!Base) Base = BaseMaterial(Owner, bMasked, M.bTwoSided, M.Cutoff);
		UMaterialInstanceDynamic* D = UMaterialInstanceDynamic::Create(Base, Owner);
		const int32 T = TexOf[Index];
		if (T != INDEX_NONE && Textures[T]) D->SetTextureParameterValue(TEXT("Base"), Textures[T]);
		// no texture at all: half the factor, so the engine's default texture (white) does not glare
		D->SetVectorParameterValue(TEXT("Factor"), T != INDEX_NONE ? M.Factor : M.Factor * 0.5f);
		Instances[Index] = D;
	}
	return Instances[Index];
}

UTexture2D* FMaterials::SetImage(int32 Tex, FImage& Image)
{
	if (!Textures.IsValidIndex(Tex) || Textures[Tex]) return nullptr;
	UTexture2D* T = Cast<UTexture2D>(FImageUtils::CreateTexture(ETextureClass::TwoD, Image, Owner,
		FPaths::GetBaseFilename(Paths[Tex]), RF_Transient, false));
	if (!T) return nullptr;
	T->SRGB = true;   // glTF base colour is sRGB
	T->MipGenSettings = TMGS_SimpleAverage;
	T->PostEditChange();
	Textures[Tex] = T;
	for (int32 I = 0; I < Mats.Num(); I++)
		if (TexOf[I] == Tex && Instances[I]) Instances[I]->SetTextureParameterValue(TEXT("Base"), T);
	return T;
}

void FMaterials::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(Textures);
	Collector.AddReferencedObjects(Instances);
	Collector.AddReferencedObjects(FlatOf);
	Collector.AddReferencedObjects(Bases);
}

// ------------------------------------------------------------------ an area at once

FResult XcxWorld::Load(AActor* Owner, const FString& Path,
	TFunctionRef<UMaterialInterface*(const FLinearColor&)> FlatMaterial, const FLinearColor* Flat)
{
	FResult R;
#if !WITH_EDITOR
	R.Error = TEXT("needs the editor's builders (run the viewer as UnrealEditor.exe -game)");
	return R;
#else
	const double T0 = FPlatformTime::Seconds();
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		R.Error = TEXT("cannot read the file");
		return R;
	}
	FReader In{Bytes};
	if (Bytes.Num() < 32 || FMemory::Memcmp(Bytes.GetData(), "XWA1", 4) != 0)
	{
		R.Error = TEXT("not an area file (tools/xcx_world.py area)");
		return R;
	}
	In.O = 4;
	const uint32 Version = In.Get<uint32>(), NumMats = In.Get<uint32>(), NumMeshes = In.Get<uint32>(), NumInst = In.Get<uint32>();
	In.Get<float>(), In.Get<float>(), In.Get<float>();
	if (Version != 1 || NumMats > 1000000 || NumMeshes > 1000000)
	{
		R.Error = FString::Printf(TEXT("version %u, this viewer reads 1"), Version);
		return R;
	}
	TArray<FMat> MatList;
	for (uint32 I = 0; I < NumMats && !In.bBad; I++) MatList.Add(ReadMat(In));
	TArray<UMaterialInterface*> FlatOf;
	if (Flat) FlatOf = {FlatMaterial(Flat[0]), FlatMaterial(Flat[1])};
	FMaterials Mats(Owner, MoveTemp(MatList), FlatOf);
	R.Materials = Mats.Num();
	if (!Flat)   // every texture now, read and made before the meshes
	{
		TArray<UTexture*> Made;
		for (int32 T = 0; T < Mats.TexturePaths().Num(); T++)
		{
			FImage Image;
			if (FImageUtils::LoadImage(*Mats.TexturePaths()[T], Image))
				if (UTexture2D* Tex = Mats.SetImage(T, Image)) Made.Add(Tex);
		}
		FTextureCompilingManager::Get().FinishCompilation(Made);
		R.Textures = Made.Num();
	}

	USceneComponent* Root = NewObject<USceneComponent>(Owner, TEXT("World"));
	Root->SetupAttachment(Owner->GetRootComponent());
	Root->RegisterComponent();
	R.Root = Root;

	TArray<UStaticMesh*> Built;
	TArray<uint8> Kinds;
	for (uint32 I = 0; I < NumMeshes && !In.bBad; I++)
	{
		FMeshData D;
		if (!ReadMesh(In, D)) break;
		UStaticMesh* Mesh = BuildMesh(Owner, D, Mats, &R.Triangles);
		R.Keep.Add(Mesh);
		Built.Add(Mesh);
		Kinds.Add(D.Kind);
	}
	TArray<TArray<FTransform>> Places;
	Places.SetNum(Built.Num());
	for (uint32 I = 0; I < NumInst && !In.bBad; I++)
	{
		FPlace P;
		ReadPlace(In, P);
		if (Places.IsValidIndex(P.Mesh)) Places[P.Mesh].Add(Placement(P.M));
	}
	if (In.bBad)
	{
		R.Error = TEXT("the file ends early");
		return R;
	}
	// terrain meshes as plain components, prop meshes as one instanced component each
	for (int32 I = 0; I < Built.Num(); I++)
	{
		if (Places[I].IsEmpty()) continue;
		if (Kinds[I] == 0 || Places[I].Num() == 1)
			for (const FTransform& T : Places[I]) AddComponent(Owner, Root, Built[I], {T}, false);
		else
			AddComponent(Owner, Root, Built[I], Places[I], true);
		R.Instances += Places[I].Num();
	}
	R.Meshes = Built.Num();
	R.Seconds = FPlatformTime::Seconds() - T0;
	return R;
#endif
}

// ------------------------------------------------------------------ a world streamed in cells

FStream::~FStream() { Stop(); }

bool FStream::Open(AActor* InOwner, USceneComponent* InRoot, const FString& Dir, const FLinearColor* Flat,
	TFunctionRef<UMaterialInterface*(const FLinearColor&)> FlatMaterial, FString& Error)
{
#if !WITH_EDITOR
	Error = TEXT("needs the editor's builders (run the viewer as UnrealEditor.exe -game)");
	return false;
#else
	Owner = InOwner;
	Root = InRoot;
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *FPaths::Combine(Dir, TEXT("world.xww"))))
	{
		Error = TEXT("no world.xww in it (tools/xcx_world.py cells)");
		return false;
	}
	FReader In{Bytes};
	if (Bytes.Num() < 28 || FMemory::Memcmp(Bytes.GetData(), "XWW1", 4) != 0)
	{
		Error = TEXT("world.xww is not a world index");
		return false;
	}
	In.O = 4;
	const uint32 Version = In.Get<uint32>();
	CellSize = In.Get<float>();
	const uint32 NumMats = In.Get<uint32>(), NumProps = In.Get<uint32>(), NumCells = In.Get<uint32>();
	In.Get<uint32>();
	if (Version != 1 || NumMats > 1000000 || NumProps > 10000000 || NumCells > 1000000 || CellSize <= 0)
	{
		Error = FString::Printf(TEXT("version %u, this viewer reads 1"), Version);
		return false;
	}
	TArray<FMat> MatList;
	for (uint32 I = 0; I < NumMats && !In.bBad; I++) MatList.Add(ReadMat(In));
	Shared = MakeShared<FShared, ESPMode::ThreadSafe>();
	Shared->Dir = Dir;
	for (uint32 I = 0; I < NumProps && !In.bBad; I++)
	{
		Shared->PropOffset.Add(In.Get<uint64>());
		Shared->PropSize.Add(In.Get<uint32>());
		In.Get<float>();
	}
	for (uint32 I = 0; I < NumCells && !In.bBad; I++)
	{
		FCellInfo C;
		C.I = In.Get<int32>();
		C.J = In.Get<int32>();
		C.Offset = In.Get<uint64>();
		C.Size = In.Get<uint32>();
		C.Places = In.Get<uint32>();
		Cells.Add(C);
	}
	if (In.bBad)
	{
		Error = TEXT("world.xww ends early");
		return false;
	}
	TArray<UMaterialInterface*> FlatOf;
	if (Flat) FlatOf = {FlatMaterial(Flat[0]), FlatMaterial(Flat[1])};
	Mats = MakeShared<FMaterials>(Owner, MoveTemp(MatList), FlatOf);
	Shared->bFlat = Flat != nullptr;
	Shared->TexturePaths = Mats->TexturePaths();
	for (int32 I = 0; I < Mats->Num(); I++) Shared->MatTexture.Add(Mats->TextureOf(I));
	Shared->PropClaimed = MakeUnique<std::atomic<uint8>[]>(NumProps);
	Shared->TexClaimed = MakeUnique<std::atomic<uint8>[]>(FMath::Max(1, Shared->TexturePaths.Num()));
	Props.SetNum(NumProps);
	State.Init(EState::None, Cells.Num());
	T0 = FPlatformTime::Seconds();
	if (!LogPath.IsEmpty()) LogLines.Add(TEXT("t,event,i,j,ms,detail"));
	return true;
#endif
}

void FStream::Request(int32 Cell)
{
	State[Cell] = EState::Reading;
	TSharedPtr<FRead> R = MakeShared<FRead>();
	R->Cell = Cell;
	R->Requested = FPlatformTime::Seconds();
	const FCellInfo Info = Cells[Cell];
	TSharedPtr<FShared, ESPMode::ThreadSafe> S = Shared;
	S->InFlight++;
	Async(EAsyncExecution::ThreadPool, [S, R, Info]()
	{
		auto ReadRange = [&S](const TCHAR* Name, uint64 Offset, uint32 Size, TArray<uint8>& Out) -> bool
		{
			TUniquePtr<IFileHandle> F(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*FPaths::Combine(S->Dir, Name)));
			Out.SetNumUninitialized(Size);
			return F && F->Seek((int64)Offset) && F->Read(Out.GetData(), Size);
		};
		auto Claim = [&S, &R](const FMeshData& M)
		{
			if (S->bFlat) return;
			for (const FUintVector3& Sec : M.Sections)
			{
				const int32 T = S->MatTexture.IsValidIndex(Sec.X) ? S->MatTexture[Sec.X] : INDEX_NONE;
				if (T == INDEX_NONE || S->TexClaimed[T].exchange(1)) continue;
				TSharedPtr<FImage> Image = MakeShared<FImage>();
				if (FImageUtils::LoadImage(*S->TexturePaths[T], *Image)) R->NewImages.Add({T, Image});
			}
		};
		TArray<uint8> Bytes;
		if (!S->bStopping && ReadRange(TEXT("cells.bin"), Info.Offset, Info.Size, Bytes))
		{
			FReader In{Bytes};
			const uint32 NM = In.Get<uint32>();
			for (uint32 I = 0; I < NM && !In.bBad; I++)
			{
				FMeshData& M = R->Meshes.AddDefaulted_GetRef();
				if (!ReadMesh(In, M)) break;
				Claim(M);
			}
			const uint32 NP = In.Get<uint32>();
			for (uint32 I = 0; I < NP && !In.bBad && I < 10000000; I++)
			{
				FPlace& P = R->Places.AddDefaulted_GetRef();
				ReadPlace(In, P);
				if (!S->PropOffset.IsValidIndex(P.Mesh)) { R->Places.Pop(); continue; }
				if (S->PropClaimed[P.Mesh].exchange(1)) continue;
				TArray<uint8> PB;
				FMeshData M;
				if (ReadRange(TEXT("props.bin"), S->PropOffset[P.Mesh], S->PropSize[P.Mesh], PB))
				{
					FReader PIn{PB};
					if (ReadMesh(PIn, M)) Claim(M);
				}
				R->NewProps.Add({P.Mesh, MoveTemp(M)});   // even when unreadable: the game thread marks it made
			}
			if (In.bBad) R->Error = TEXT("the cell's record ends early");
		}
		else if (!S->bStopping)
			R->Error = TEXT("cannot read cells.bin");
		FScopeLock L(&S->Lock);
		S->Done.Add(R);
		S->InFlight--;
	});
}

bool FStream::BuildStep(FRead& R)
{
	// steps: the new textures, the new prop meshes, the cell's own meshes, then its components once every prop it
	// places is built (another cell's read may still be bringing one)
	const double Start = FPlatformTime::Seconds();
	auto Took = [this, Start](int32 Kind) { SlowestStep[Kind] = FMath::Max(SlowestStep[Kind], FPlatformTime::Seconds() - Start); };
	int32 Step = R.Step;
	if (Step < R.NewImages.Num())
	{
		if (Mats->SetImage(R.NewImages[Step].Key, *R.NewImages[Step].Value)) TexturesMade++;
		R.NewImages[Step].Value.Reset();
		R.Step++;
		Took(0);
		return false;
	}
	Step -= R.NewImages.Num();
	if (Step < R.NewProps.Num())
	{
		const TPair<uint32, FMeshData>& P = R.NewProps[Step];
		Props[P.Key] = P.Value.Indices.IsEmpty() ? nullptr : BuildMesh(Owner, P.Value, *Mats);
		if (!Props[P.Key]) Props[P.Key] = NewObject<UStaticMesh>(Owner, NAME_None, RF_Transient);   // made, empty
		PropsBuilt++;
		R.Step++;
		Took(1);
		return false;
	}
	Step -= R.NewProps.Num();
	if (State[R.Cell] == EState::Cancelled)   // dropped while it was read, or while it was placed
	{
		if (FLive* L = Live.Find(R.Cell))
		{
			for (UStaticMeshComponent* C : L->Components)
				if (C) C->DestroyComponent();
			Live.Remove(R.Cell);
		}
		State[R.Cell] = EState::None;
		return true;
	}
	if (State[R.Cell] != EState::Reading) return true;
	if (Step < R.Meshes.Num())
	{
		R.Built.Add(BuildMesh(Owner, R.Meshes[Step], *Mats));
		R.Meshes[Step] = FMeshData();
		R.Step++;
		Took(2);
		return false;
	}
	if (!R.bPlacing)
	{
		for (const FPlace& P : R.Places)
			if (!Props[P.Mesh]) return false;   // waiting for another read
		FLive& L = Live.FindOrAdd(R.Cell);
		for (UStaticMesh* M : R.Built)
		{
			L.Meshes.Add(M);
			L.Components.Add(AddComponent(Owner, Root, M, {}, false));
		}
		TMap<uint32, TArray<FTransform>> ByProp;
		for (const FPlace& P : R.Places) ByProp.FindOrAdd(P.Mesh).Add(Placement(P.M));
		for (TPair<uint32, TArray<FTransform>>& P : ByProp) R.Groups.Add({P.Key, MoveTemp(P.Value)});
		R.bPlacing = true;
		R.Step++;
		Took(3);
		return false;
	}
	if (R.NextGroup < R.Groups.Num())
	{
		const TPair<uint32, TArray<FTransform>>& G = R.Groups[R.NextGroup++];
		Live.FindOrAdd(R.Cell).Components.Add(AddComponent(Owner, Root, Props[G.Key], G.Value, G.Value.Num() > 1));
		R.Step++;
		Took(3);
		if (R.NextGroup < R.Groups.Num()) return false;
	}
	State[R.Cell] = EState::Live;
	Loaded++;
	MostLive = FMath::Max(MostLive, Live.Num());
	const double Ms = 1000 * (FPlatformTime::Seconds() - R.Requested);
	SlowestCell = FMath::Max(SlowestCell, Ms);
	if (!LogPath.IsEmpty())
		LogLines.Add(FString::Printf(TEXT("%.3f,load,%d,%d,%.1f,%d meshes %d placements %d new props %d textures"),
			FPlatformTime::Seconds() - T0, Cells[R.Cell].I, Cells[R.Cell].J, Ms, R.Built.Num(), R.Places.Num(),
			R.NewProps.Num(), R.NewImages.Num()));
	return true;
}

void FStream::Drop(int32 Cell)
{
	if (FLive* L = Live.Find(Cell))
	{
		const double Start = FPlatformTime::Seconds();
		for (UStaticMeshComponent* C : L->Components)
			if (C) C->DestroyComponent();
		const int32 Components = L->Components.Num();
		Live.Remove(Cell);
		Dropped++;
		const double Took = FPlatformTime::Seconds() - Start;
		SlowestDrop = FMath::Max(SlowestDrop, Took);
		if (!LogPath.IsEmpty())
			LogLines.Add(FString::Printf(TEXT("%.3f,drop,%d,%d,%.2f,%d components"), Start - T0, Cells[Cell].I,
				Cells[Cell].J, 1000 * Took, Components));
	}
	State[Cell] = State[Cell] == EState::Reading ? EState::Cancelled : EState::None;
}

void FStream::Tick(double X, double Z)
{
	if (!Shared) return;
	const double Start = FPlatformTime::Seconds();

	// what is wanted: by the distance from the point to the cell's square
	auto Distance = [this, X, Z](const FCellInfo& C)
	{
		const double X0 = C.I * (double)CellSize, Z0 = C.J * (double)CellSize;
		const double DX = FMath::Max3(X0 - X, 0.0, X - (X0 + CellSize));
		const double DZ = FMath::Max3(Z0 - Z, 0.0, Z - (Z0 + CellSize));
		return FMath::Sqrt(DX * DX + DZ * DZ);
	};
	TArray<TPair<double, int32>> Want, Far;
	for (int32 I = 0; I < Cells.Num(); I++)
	{
		const double D = Distance(Cells[I]);
		if (State[I] == EState::None && D <= Radius) Want.Add({D, I});
		else if ((State[I] == EState::Reading || State[I] == EState::Live) && D > Radius + CellSize) Far.Add({D, I});
	}
	// at most MaxDrops a tick, the farthest first: after a map jump some thirty cells go at once, and destroying all
	// their components in one tick held a frame for 111 ms
	Far.Sort([](const TPair<double, int32>& A, const TPair<double, int32>& B) { return A.Key > B.Key; });
	for (int32 K = 0; K < Far.Num() && K < MaxDrops; K++) Drop(Far[K].Value);
	Want.Sort([](const TPair<double, int32>& A, const TPair<double, int32>& B) { return A.Key < B.Key; });
	for (const TPair<double, int32>& W : Want)
	{
		if (Shared->InFlight.load() >= MaxInFlight) break;
		Request(W.Value);
	}

	{
		FScopeLock L(&Shared->Lock);
		Building.Append(Shared->Done);
		Shared->Done.Reset();
	}
	// nearest first; and while a cell within CatchUpRange of the point is not drawn yet (after a map jump, at the
	// start) the larger budget: a view with nothing in it is worse than a few slow frames
	Building.Sort([this, &Distance](const TSharedPtr<FRead>& A, const TSharedPtr<FRead>& B)
		{ return Distance(Cells[A->Cell]) < Distance(Cells[B->Cell]); });
	double Allowed = Budget;
	for (int32 I = 0; I < Cells.Num(); I++)
		if (State[I] != EState::Live && Distance(Cells[I]) <= CatchUpRange)
		{
			Allowed = FMath::Max(Budget, CatchUpBudget);
			break;
		}
	// build: the reads in order, as many steps as fit in the budget (at least one)
	int32 Steps = 0;
	bool bProgress = true;
	while (bProgress && !Building.IsEmpty())
	{
		bProgress = false;
		for (int32 I = 0; I < Building.Num(); I++)
		{
			FRead& R = *Building[I];
			if (!R.Error.IsEmpty())
			{
				UE_LOG(LogTemp, Warning, TEXT("xcx viewer: world cell %d,%d: %s"), Cells[R.Cell].I, Cells[R.Cell].J, *R.Error);
				if (State[R.Cell] == EState::Reading) State[R.Cell] = EState::Live;   // not asked for again while near
				R.Error.Empty();
			}
			const int32 Before = R.Step;
			const bool bDone = BuildStep(R);
			if (bDone)
			{
				Building.RemoveAt(I);
				Steps++;
				bProgress = true;
				break;
			}
			if (R.Step != Before)
			{
				Steps++;
				bProgress = true;
				break;
			}
		}
		if (FPlatformTime::Seconds() - Start > Allowed) break;
	}
	const double Took = FPlatformTime::Seconds() - Start;
	if (Steps)
	{
		TotalBuild += Took;
		SlowestTick = FMath::Max(SlowestTick, Took);
		if (!LogPath.IsEmpty())
			LogLines.Add(FString::Printf(TEXT("%.3f,tick,,,%.2f,%d steps"), Start - T0, 1000 * Took, Steps));
	}
}

void FStream::Stop()
{
	if (!Shared) return;
	Shared->bStopping = true;
	while (Shared->InFlight.load() > 0) FPlatformProcess::Sleep(0.001f);
	if (!LogPath.IsEmpty() && !LogLines.IsEmpty())
	{
		FFileHelper::SaveStringArrayToFile(LogLines, *LogPath);
		LogLines.Empty();
	}
}

FString FStream::Summary() const
{
	return FString::Printf(TEXT("%d cells loaded, %d dropped, at most %d at once; %d prop meshes and %d textures made; "
		"building took %.2f s in all, the slowest tick %.1f ms (the slowest step: a texture %.1f ms, a prop mesh %.1f ms, "
		"a cell's mesh %.1f ms, components %.1f ms; a drop %.1f ms); a cell took at most %.0f ms from asked to drawn"),
		Loaded, Dropped, MostLive, PropsBuilt, TexturesMade, TotalBuild, 1000 * SlowestTick, 1000 * SlowestStep[0],
		1000 * SlowestStep[1], 1000 * SlowestStep[2], 1000 * SlowestStep[3], 1000 * SlowestDrop, SlowestCell);
}

void FStream::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(Props);
	for (TPair<int32, FLive>& L : Live)
	{
		Collector.AddReferencedObjects(L.Value.Meshes);
		Collector.AddReferencedObjects(L.Value.Components);
	}
	for (TSharedPtr<FRead>& R : Building) Collector.AddReferencedObjects(R->Built);
}
