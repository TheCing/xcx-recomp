#include "XcxWorld.h"

#include "XcxBridgeSample.h"

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "ImageUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "StaticMeshAttributes.h"
#include "TextureCompiler.h"

using namespace XcxBridge;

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

	struct FMat { FString Name, Texture; FLinearColor Factor; uint8 Alpha = 0; float Cutoff = 0.5f; bool bTwoSided = false; };

	// The game's space to Unreal's: a mirror (XcxBridgeSample.h), so a placement's matrix R becomes B R B^T and a
	// triangle's corners swap to keep its front face.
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

	// One base material per kind: base colour = the texture times the factor; masked ones cut out where the texture's
	// alpha times the factor's is under the cutoff (the parameter "Cutoff" is not a material parameter in Unreal, so
	// each cutoff the area uses gets its own material).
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

XcxWorld::FResult XcxWorld::Load(AActor* Owner, const FString& Path,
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
	if (Version != 1 || NumMats > 100000 || NumMeshes > 1000000)
	{
		R.Error = FString::Printf(TEXT("version %u, this viewer reads 1"), Version);
		return R;
	}

	// materials
	TArray<FMat> Mats;
	for (uint32 I = 0; I < NumMats && !In.bBad; I++)
	{
		FMat M;
		M.Name = In.Text();
		const float F0 = In.Get<float>(), F1 = In.Get<float>(), F2 = In.Get<float>(), F3 = In.Get<float>();
		M.Factor = FLinearColor(F0, F1, F2, F3);
		M.Texture = In.Text();
		M.Alpha = In.Get<uint8>();
		M.Cutoff = In.Get<float>();
		M.bTwoSided = In.Get<uint8>() != 0;
		Mats.Add(M);
	}
	TArray<UMaterialInterface*> MatOf;   // per material, for terrain (0) and props (1) in flat mode
	TArray<UMaterialInterface*> FlatOf;
	if (Flat)
	{
		FlatOf = {FlatMaterial(Flat[0]), FlatMaterial(Flat[1])};
	}
	else
	{
		TMap<FString, UTexture2D*> Textures;
		TMap<FString, UMaterial*> Bases;
		for (const FMat& M : Mats)
		{
			UTexture2D* T = nullptr;
			if (!M.Texture.IsEmpty())
			{
				if (UTexture2D** Found = Textures.Find(M.Texture))
					T = *Found;
				else
				{
					FImage Image;
					if (FImageUtils::LoadImage(*M.Texture, Image))
					{
						T = Cast<UTexture2D>(FImageUtils::CreateTexture(ETextureClass::TwoD, Image, Owner,
							FPaths::GetBaseFilename(M.Texture), RF_Transient, false));
						if (T)
						{
							T->SRGB = true;   // glTF base colour is sRGB
							T->MipGenSettings = TMGS_SimpleAverage;
							T->PostEditChange();
							R.Keep.Add(T);
						}
					}
					Textures.Add(M.Texture, T);
				}
			}
			const bool bMasked = M.Alpha == 1;
			const FString Key = FString::Printf(TEXT("%d%d%.3f"), bMasked, M.bTwoSided, bMasked ? M.Cutoff : 0.f);
			UMaterial*& Base = Bases.FindOrAdd(Key);
			if (!Base)
			{
				Base = BaseMaterial(Owner, bMasked, M.bTwoSided, M.Cutoff);
				R.Keep.Add(Base);
			}
			UMaterialInstanceDynamic* D = UMaterialInstanceDynamic::Create(Base, Owner);
			if (T) D->SetTextureParameterValue(TEXT("Base"), T);
			D->SetVectorParameterValue(TEXT("Factor"), T ? M.Factor : M.Factor * 0.5f);
			R.Keep.Add(D);
			MatOf.Add(D);
		}
		TArray<UTexture*> All;
		for (const TPair<FString, UTexture2D*>& P : Textures) if (P.Value) All.Add(P.Value);
		FTextureCompilingManager::Get().FinishCompilation(All);
		R.Textures = All.Num();
	}
	R.Materials = Mats.Num();

	USceneComponent* Root = NewObject<USceneComponent>(Owner, TEXT("World"));
	Root->SetupAttachment(Owner->GetRootComponent());
	Root->RegisterComponent();
	R.Root = Root;

	// meshes
	struct FBuilt { UStaticMesh* Mesh = nullptr; uint8 Kind = 0; };
	TArray<FBuilt> Built;
	for (uint32 I = 0; I < NumMeshes && !In.bBad; I++)
	{
		const uint8 Kind = In.Get<uint8>();
		const uint32 NV = In.Get<uint32>();
		const float* V = reinterpret_cast<const float*>(In.Take((int64)NV * 32));
		const uint32 NI = In.Get<uint32>();
		const uint32* Idx = reinterpret_cast<const uint32*>(In.Take((int64)NI * 4));
		const uint32 NS = In.Get<uint32>();
		TArray<FUintVector3> Sections;
		for (uint32 S = 0; S < NS; S++)
		{
			const uint32 A = In.Get<uint32>(), B = In.Get<uint32>(), C = In.Get<uint32>();
			Sections.Add(FUintVector3(A, B, C));
		}
		if (In.bBad) break;

		FMeshDescription Desc;
		FStaticMeshAttributes Attr(Desc);
		Attr.Register();
		TVertexAttributesRef<FVector3f> Pos = Attr.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> Nrm = Attr.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector2f> Uv = Attr.GetVertexInstanceUVs();
		TPolygonGroupAttributesRef<FName> Slot = Attr.GetPolygonGroupMaterialSlotNames();
		Desc.ReserveNewVertices(NV);
		Desc.ReserveNewVertexInstances(NV);
		Desc.ReserveNewTriangles(NI / 3);
		for (uint32 K = 0; K < NV; K++)
		{
			const float* P = V + 8 * K;
			const FVertexID Vid = Desc.CreateVertex();
			Pos[Vid] = FVector3f(ToUnreal(FVector3f(P[0], P[1], P[2])));
			const FVertexInstanceID Iid = Desc.CreateVertexInstance(Vid);
			Nrm[Iid] = FVector3f(Dir(P + 3).GetSafeNormal());
			Uv.Set(Iid, 0, FVector2f(P[6], P[7]));
		}
		UStaticMesh* Mesh = NewObject<UStaticMesh>(Owner, NAME_None, RF_Transient);
		for (int32 S = 0; S < Sections.Num(); S++)
		{
			const FPolygonGroupID G = Desc.CreatePolygonGroup();
			const FName SlotName(*FString::Printf(TEXT("S%d"), S));
			Slot[G] = SlotName;
			const uint32 MatIndex = Sections[S].X;
			UMaterialInterface* M = Flat ? FlatOf[Kind ? 1 : 0] : (MatOf.IsValidIndex(MatIndex) ? MatOf[MatIndex] : nullptr);
			Mesh->GetStaticMaterials().Add(FStaticMaterial(M, SlotName));
			for (uint32 T = Sections[S].Y; T + 2 < Sections[S].Y + Sections[S].Z && T + 2 < NI; T += 3)
			{
				// glTF's order as it is: the mirror into Unreal's left-handed space turns glTF's counter-clockwise front
				// faces into the clockwise ones Unreal draws (seen in the viewer: the swapped order culled the ground)
				Desc.CreateTriangle(G, {FVertexInstanceID(Idx[T]), FVertexInstanceID(Idx[T + 1]), FVertexInstanceID(Idx[T + 2])});
				R.Triangles++;
			}
		}
		UStaticMesh::FBuildMeshDescriptionsParams Params;
		Params.bBuildSimpleCollision = false;
		Params.bFastBuild = true;
		Params.bAllowCpuAccess = false;
		Mesh->BuildFromMeshDescriptions({&Desc}, Params);
		R.Keep.Add(Mesh);
		Built.Add({Mesh, Kind});
	}

	// placements: terrain meshes as plain components, prop meshes as one instanced component each
	TArray<TArray<FTransform>> Places;
	Places.SetNum(Built.Num());
	for (uint32 I = 0; I < NumInst && !In.bBad; I++)
	{
		const uint32 Mi = In.Get<uint32>();
		float M[12];
		for (float& F : M) F = In.Get<float>();
		if (Places.IsValidIndex(Mi)) Places[Mi].Add(Placement(M));
	}
	if (In.bBad)
	{
		R.Error = TEXT("the file ends early");
		return R;
	}
	for (int32 I = 0; I < Built.Num(); I++)
	{
		if (Places[I].IsEmpty()) continue;
		if (Built[I].Kind == 0 || Places[I].Num() == 1)
		{
			for (const FTransform& T : Places[I])
			{
				UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(Owner);
				C->SetStaticMesh(Built[I].Mesh);
				C->SetupAttachment(Root);
				C->SetWorldTransform(T);
				C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				C->RegisterComponent();
			}
		}
		else
		{
			UHierarchicalInstancedStaticMeshComponent* C = NewObject<UHierarchicalInstancedStaticMeshComponent>(Owner);
			C->SetStaticMesh(Built[I].Mesh);
			C->SetupAttachment(Root);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->RegisterComponent();
			C->AddInstances(Places[I], false, true);
		}
		R.Instances += Places[I].Num();
	}
	R.Meshes = Built.Num();
	R.Seconds = FPlatformTime::Seconds() - T0;
	return R;
#endif
}
