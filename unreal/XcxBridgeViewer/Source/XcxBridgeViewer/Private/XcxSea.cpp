#include "XcxSea.h"

#include "Dom/JsonObject.h"
#include "Engine/Texture2D.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_EDITOR
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCameraVectorWS.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionPixelDepth.h"
#include "Materials/MaterialExpressionSceneColor.h"
#include "Materials/MaterialExpressionSceneDepth.h"
#include "Materials/MaterialExpressionScreenPosition.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionUtils.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "TextureCompiler.h"
#endif

// What the material does is the game's own sea shader, the fragment shader of the SEA_01 draw read back with
// spirv-cross from a frame dump (docs/xcx-unreal-bridge.md, "How the game draws the sea"), with these changes:
// - It shades in world space. The game works in view space; every direction it uses is turned into world space by
//   tools/xcx_shoreline.py frame_uniforms, and dot products between directions are the same in both.
// - The light mask the game reads from a full-screen target (its texture slot 6) is taken as 1, no shadow on the water.
// - Its constant buffer c1 is not in the frame dump (vk_dump.c lists c3 and up), so the refraction offset's limits
//   and the horizon fog's weight are our guesses, RefractLimit and HorizonWeight below.
// - Its view-space normal's z enters the light terms as |z|; from above the water that is z, which is what is used.
// - The animation clock: the material's UV scrolls are in the game's animation frames, taken here as 30 a second
//   (the game draws 30 frames a second); one dump gave frame 1199.6 for every layer, which fixes the rate's phase,
//   not its speed.
namespace
{
	constexpr double AnimFramesPerSecond = 30;
	constexpr double RefractLimit = 0.05;    // the game's c1[0].x and -c1[0].y: the largest screen-UV offset
	constexpr double HorizonWeight = 1;      // the game's c1[1].x

	FString F(double V)
	{
		FString S = FString::Printf(TEXT("%.9g"), V);
		if (!S.Contains(TEXT(".")) && !S.Contains(TEXT("e")) && !S.Contains(TEXT("n"))) S += TEXT(".0");
		return S;
	}

	TArray<double> Nums(const TSharedPtr<FJsonObject>& O, const TCHAR* Key)
	{
		TArray<double> R;
		const TArray<TSharedPtr<FJsonValue>>* A;
		if (O && O->TryGetArrayField(Key, A))
			for (const TSharedPtr<FJsonValue>& V : *A) R.Add(V->AsNumber());
		return R;
	}

	// row k (a vec4) of the frame's uniform buffer Name ("c3", "c4", "c6")
	TArray<double> Row(const TSharedPtr<FJsonObject>& Frame, const TCHAR* Name, int32 K)
	{
		const TArray<TSharedPtr<FJsonValue>>* A;
		if (Frame->TryGetArrayField(Name, A) && A->IsValidIndex(K))
		{
			TArray<double> R;
			for (const TSharedPtr<FJsonValue>& V : (*A)[K]->AsArray()) R.Add(V->AsNumber());
			if (R.Num() == 4) return R;
		}
		return {0, 0, 0, 0};
	}

	FString V3(const TArray<double>& V) { return FString::Printf(TEXT("float3(%s, %s, %s)"), *F(V[0]), *F(V[1]), *F(V[2])); }

	// a direction in the game's world space (x, y up, z) as an Unreal one (z, -x, y): XcxViewerActor.cpp ToUnreal
	FString ToUe(const TArray<double>& V) { return FString::Printf(TEXT("float3(%s, %s, %s)"), *F(V[2]), *F(-V[0]), *F(V[1])); }

	// One of the material's UV layers in HLSL: its 2 x 4 matrix on the sea's UV, the translation of an axis with a track
	// running linearly from the track's first value to its last and starting again (tools/xcx_envmodel.py uv_layers).
	FString Layer(const TSharedPtr<FJsonObject>& L)
	{
		const TArray<double> M = Nums(L, TEXT("matrix"));
		FString Axes[2];
		for (int32 Row = 0; Row < 2; Row++)
		{
			FString Move = F(M[Row * 4 + 3]);
			const TSharedPtr<FJsonObject>* T;
			if (L->TryGetObjectField(Row ? TEXT("v") : TEXT("u"), T))
			{
				const double From = (*T)->GetNumberField(TEXT("from")), To = (*T)->GetNumberField(TEXT("to"));
				const double PerFrame = (*T)->GetNumberField(TEXT("per_frame")), First = (*T)->GetNumberField(TEXT("first"));
				const double Span = PerFrame != 0 ? (To - From) / PerFrame : 1;
				Move = FString::Printf(TEXT("(%s + %s * frac((f - %s) / %s))"), *F(From), *F(To - From), *F(First), *F(Span));
			}
			Axes[Row] = FString::Printf(TEXT("%s * uv.x + %s * uv.y + %s"), *F(M[Row * 4]), *F(M[Row * 4 + 1]), *Move);
		}
		return FString::Printf(TEXT("float2(%s, %s)"), *Axes[0], *Axes[1]);
	}
}

XcxSea::FResult XcxSea::Build(UObject* Outer, const FString& Dir)
{
	FResult R;
#if !WITH_EDITOR
	R.Error = TEXT("the sea material is built with the editor's material compiler: run the viewer as UnrealEditor.exe -game");
	return R;
#else
	FString Text;
	TSharedPtr<FJsonObject> J;
	if (!FFileHelper::LoadFileToString(Text, *FPaths::Combine(Dir, TEXT("sea.json"))) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), J) || !J)
	{
		R.Error = FString::Printf(TEXT("no sea.json in %s (tools/xcx_shoreline.py sea)"), *Dir);
		return R;
	}
	const TSharedPtr<FJsonObject>* FrameP, * UvP, * VertexP, * WorldP, * DeepP;
	const TArray<TSharedPtr<FJsonValue>>* LayersP, * TexturesP;
	if (!J->TryGetObjectField(TEXT("frame"), FrameP) || !J->TryGetObjectField(TEXT("uv"), UvP) ||
		!J->TryGetObjectField(TEXT("vertex"), VertexP) || !(*FrameP)->TryGetObjectField(TEXT("world"), WorldP) ||
		!J->TryGetArrayField(TEXT("layers"), LayersP) || LayersP->Num() != 9 ||
		!J->TryGetArrayField(TEXT("textures"), TexturesP) || TexturesP->Num() != 5)
	{
		R.Error = TEXT("sea.json lacks frame, uv, vertex, nine layers or five textures");
		return R;
	}
	const TSharedPtr<FJsonObject> Frame = *FrameP, World = *WorldP, Vertex = *VertexP;
	R.Deep = FLinearColor(0.02f, 0.05f, 0.1f);
	if (J->TryGetObjectField(TEXT("deep"), DeepP))
	{
		const TArray<TSharedPtr<FJsonValue>>* Cs;
		if ((*DeepP)->TryGetArrayField(TEXT("colours"), Cs) && Cs->Num() > 0)
		{
			const TArray<TSharedPtr<FJsonValue>>& C = (*Cs)[0]->AsArray();
			if (C.Num() >= 3) R.Deep = FLinearColor(FColor(C[0]->AsNumber(), C[1]->AsNumber(), C[2]->AsNumber()));
		}
	}

	// The five textures, in the material's slot order (tools/xcx_shoreline.py cmd_sea): the reflection, the large-scale
	// colour, the normal map, the normal layers' mask and the wave colour. The game's are UNORM, read without an sRGB
	// decode (its shader raises colours to the power 2.2 itself), so these are linear too.
	static const TCHAR* const SlotNames[5] = {TEXT("REF"), TEXT("WDEP"), TEXT("NRM"), TEXT("MASK"), TEXT("WAVE")};
	UMaterial* Mat = NewObject<UMaterial>(Outer, TEXT("XcxSea"), RF_Transient);
	UMaterialExpressionTextureObject* Tex[5];
	for (int32 I = 0; I < 5; I++)
	{
		const FString Name = (*TexturesP)[I]->AsObject()->GetStringField(TEXT("name"));
		const FString Png = FPaths::Combine(Dir, Name + TEXT(".png"));
		FImage Image;
		if (!FImageUtils::LoadImage(*Png, Image))
		{
			R.Error = FString::Printf(TEXT("cannot read %s (xc3_tex makes it from %s.witex)"), *Png, *Name);
			return R;
		}
		UTexture2D* T = Cast<UTexture2D>(FImageUtils::CreateTexture(ETextureClass::TwoD, Image, Outer, Name, RF_Transient, false));
		if (!T)
		{
			R.Error = FString::Printf(TEXT("cannot make a texture of %s"), *Png);
			return R;
		}
		T->SRGB = false;
		T->CompressionSettings = TC_VectorDisplacementmap;   // uncompressed 8-bit RGBA
		T->MipGenSettings = TMGS_SimpleAverage;
		T->Filter = TF_Trilinear;   // the game's samplers: trilinear, no anisotropy, LOD bias -1 (frame dump; the bias is in the HLSL)
		T->PostEditChange();
		FTextureCompilingManager::Get().FinishCompilation({T});
		R.Textures.Add(T);
		Tex[I] = NewObject<UMaterialExpressionTextureObject>(Mat);
		Tex[I]->Texture = T;
		Tex[I]->SamplerType = MaterialExpressionUtils::GetSamplerTypeForTexture(T);
	}

	// The HLSL both custom nodes start with: the sea's UV from the world position, the scrolled layers, and the normal
	// the game blends from four normal-map samples (weights c4[23].xy for two of them, the mask for the other two).
	const TArray<double> U = Nums(*UvP, TEXT("u")), V = Nums(*UvP, TEXT("v"));
	const TArray<double> C18 = Row(Frame, TEXT("c4"), 18), C23 = Row(Frame, TEXT("c4"), 23);
	const TArray<double> Nor = Nums(Vertex, TEXT("normal")), Tan = Nums(Vertex, TEXT("tangent"));
	FString L[9];
	for (int32 I = 0; I < 9; I++) L[I] = Layer((*LayersP)[I]->AsObject());
	const FString Common = FString::Printf(TEXT(
		"float3 xw = float3(-WP.y, WP.z, WP.x) * 0.01;\n"   // the game's world, metres
		"float2 uv = float2(%s * xw.x + %s * xw.z + %s, %s * xw.x + %s * xw.z + %s);\n"
		"float f = T * %s;\n"
		"float m = Texture2DSampleBias(MASK, MASKSampler, uv * float2(%s, %s), -1).x;\n"
		"float2 a0 = Texture2DSampleBias(NRM, NRMSampler, %s, -1).xy * 2 - 1;\n"
		"float2 a1 = Texture2DSampleBias(NRM, NRMSampler, %s, -1).xy * 2 - 1;\n"
		"float2 a2 = Texture2DSampleBias(NRM, NRMSampler, %s, -1).xy * 2 - 1;\n"
		"float2 a3 = Texture2DSampleBias(NRM, NRMSampler, %s, -1).xy * 2 - 1;\n"
		"float4 z4 = sqrt(max(1 - float4(dot(a0, a0), dot(a1, a1), dot(a2, a2), dot(a3, a3)), 0));\n"
		"float4 wt = float4(%s, %s, m, m);\n"
		"float tx = dot(wt, float4(a0.x, a1.x, a2.x, a3.x));\n"
		"float by = dot(wt, float4(a0.y, a1.y, a2.y, a3.y));\n"
		"float nz = dot(wt, z4);\n"
		"float3 tn = %s, nn = %s, bn = cross(nn, tn) * %s;\n"   // the mesh's tangent frame (the game's vertex shader)
		"float3 nx = normalize(tx * tn + by * bn + nz * nn);\n"
		"float3 N = float3(nx.z, -nx.x, nx.y);\n"),
		*F(U[0]), *F(U[1]), *F(U[2]), *F(V[0]), *F(V[1]), *F(V[2]), *F(AnimFramesPerSecond), *F(C18[0]), *F(C18[1]),
		*L[2], *L[1], *L[3], *L[4], *F(C23[1]), *F(C23[0]), *V3(Tan), *V3(Nor), *F(Tan[3]));

	auto Add = [&](UMaterialExpression* E) { Mat->GetExpressionCollection().AddExpression(E); return E; };
	for (UMaterialExpressionTextureObject* T : Tex) Add(T);
	auto* WP = Cast<UMaterialExpressionWorldPosition>(Add(NewObject<UMaterialExpressionWorldPosition>(Mat)));
	auto* Time = Cast<UMaterialExpressionTime>(Add(NewObject<UMaterialExpressionTime>(Mat)));
	auto* Screen = Cast<UMaterialExpressionScreenPosition>(Add(NewObject<UMaterialExpressionScreenPosition>(Mat)));
	auto* Depth = Cast<UMaterialExpressionPixelDepth>(Add(NewObject<UMaterialExpressionPixelDepth>(Mat)));
	auto* Cam = Cast<UMaterialExpressionCameraVectorWS>(Add(NewObject<UMaterialExpressionCameraVectorWS>(Mat)));
	UMaterialExpressionTransform* Axis[2];
	for (int32 I = 0; I < 2; I++)   // the camera's right and up in world space: view-space x and y
	{
		auto* C = Cast<UMaterialExpressionConstant3Vector>(Add(NewObject<UMaterialExpressionConstant3Vector>(Mat)));
		C->Constant = I ? FLinearColor(0, 1, 0) : FLinearColor(1, 0, 0);
		Axis[I] = Cast<UMaterialExpressionTransform>(Add(NewObject<UMaterialExpressionTransform>(Mat)));
		Axis[I]->TransformSourceType = TRANSFORMSOURCE_View;
		Axis[I]->TransformType = TRANSFORM_World;
		Axis[I]->Input.Connect(0, C);
	}
	auto Custom = [&](const FString& Code, ECustomMaterialOutputType Type, std::initializer_list<TPair<const TCHAR*, UMaterialExpression*>> In)
	{
		auto* C = Cast<UMaterialExpressionCustom>(Add(NewObject<UMaterialExpressionCustom>(Mat)));
		C->Code = Code;
		C->OutputType = Type;
		C->Inputs.Reset();
		for (const TPair<const TCHAR*, UMaterialExpression*>& P : In)
		{
			FCustomInput& I = C->Inputs.AddDefaulted_GetRef();
			I.InputName = P.Key;
			I.Input.Connect(0, P.Value);
		}
		return C;
	};

	// 1. Where the refracted scene is read: the screen position moved by the normal's screen-space x and y, less with
	// distance and towards the screen's edges.
	UMaterialExpressionCustom* Refract = Custom(Common + FString::Printf(TEXT(
		"float2 ndc = float2(SP.x * 2 - 1, 1 - SP.y * 2);\n"
		"float k = 1 / (D * 0.01 + 1);\n"
		"float du = clamp(dot(N, CR) * sqrt(1 - abs(ndc.x)) * k * 0.7, %s, %s);\n"
		"float dv = clamp(dot(N, CU) * 0.1 * sqrt(1 - abs(ndc.y)) * k * 0.7, %s, %s);\n"
		"return SP + float2(du, dv);\n"), *F(-RefractLimit), *F(RefractLimit), *F(-RefractLimit), *F(RefractLimit)),
		CMOT_Float2, {{TEXT("WP"), WP}, {TEXT("T"), Time}, {TEXT("SP"), Screen}, {TEXT("D"), Depth},
		{TEXT("CR"), Axis[0]}, {TEXT("CU"), Axis[1]}, {TEXT("NRM"), Tex[2]}, {TEXT("MASK"), Tex[3]}});
	UMaterialExpressionSceneDepth* SceneDepth[2];
	UMaterialExpressionSceneColor* SceneColor[2];
	for (int32 I = 0; I < 2; I++)   // [0] behind the pixel, [1] at the refracted position
	{
		SceneDepth[I] = Cast<UMaterialExpressionSceneDepth>(Add(NewObject<UMaterialExpressionSceneDepth>(Mat)));
		SceneColor[I] = Cast<UMaterialExpressionSceneColor>(Add(NewObject<UMaterialExpressionSceneColor>(Mat)));
		SceneDepth[I]->InputMode = SceneColor[I]->InputMode = EMaterialSceneAttributeInputMode::Coordinates;
		SceneDepth[I]->Input.Connect(0, I ? (UMaterialExpression*)Refract : Screen);
		SceneColor[I]->Input.Connect(0, I ? (UMaterialExpression*)Refract : Screen);
	}

	// 2. The colour: the scene under the water tinted by its depth, the reflection, the waves' colour lit by the two
	// lights, their highlights and the fog, in the game's order; alpha from the water's depth.
	const TArray<double> C3_14 = Row(Frame, TEXT("c3"), 14), C3_23 = Row(Frame, TEXT("c3"), 23);
	const TArray<double> C19 = Row(Frame, TEXT("c4"), 19), C20 = Row(Frame, TEXT("c4"), 20), C21 = Row(Frame, TEXT("c4"), 21);
	const TArray<double> C22 = Row(Frame, TEXT("c4"), 22), C24 = Row(Frame, TEXT("c4"), 24), C25 = Row(Frame, TEXT("c4"), 25);
	const TArray<double> C26 = Row(Frame, TEXT("c4"), 26), Colour = Nums(Vertex, TEXT("colour"));
	const TArray<double> C6_5 = Row(Frame, TEXT("c6"), 5), C6_3 = Row(Frame, TEXT("c6"), 3), C6_4 = Row(Frame, TEXT("c6"), 4);
	FString Code = Common;
	Code += FString::Printf(TEXT(
		"float3 E = -CV;\n"            // camera to pixel
		"float dm = D * 0.01;\n"
		"float3 scene = SDR * 0.01 < dm ? SC0 : SCR;\n"   // a refracted point in front of the water is not under it
		"float th = SD0 * 0.01 - dm;\n"
		"float3 under = lerp(scene, lerp(%s, %s, saturate(th * %s)), saturate(th * %s + dm * 0.00016) * %s);\n"),
		*V3(C19), *V3(C20), *F(C20[3]), *F(C19[3]), *F(C21[0]));
	Code += FString::Printf(TEXT(
		"float3 L1 = %s, L2 = %s, UP = %s, SUN = %s;\n"
		"float p = exp2(%s * 12);\n"
		"float nl1 = saturate(dot(N, L1)), nl2 = saturate(dot(N, L2));\n"
		"float3 h1 = normalize(L1 - E), h2 = normalize(L2 - E);\n"
		"float s1 = saturate(nl1 * pow(saturate(dot(N, h1)), p) * (p + 1) / saturate(dot(h1, L1)) * 0.0625);\n"
		"float s2 = saturate(nl2 * pow(saturate(dot(N, h2)), p) * (p + 1) / saturate(dot(h2, L2)) * 0.0625);\n"
		"float hz0 = saturate(1 - abs(dot(E, UP)));\n"
		"float hz1 = pow(hz0, %s);\n"
		"float hz = hz1 + saturate((hz1 - 0.8) * 5) * (hz0 * %s - hz1);\n"
		"float sun = pow(saturate(dot(E, SUN)), %s);\n"
		"float3 diff = nl2 * %s + nl1 * %s + %s;\n"
		"float fres = saturate(dot(E, N) + %s + %s);\n"),
		*ToUe(Nums(World, TEXT("light1"))), *ToUe(Nums(World, TEXT("light2"))), *ToUe(Nums(World, TEXT("up"))),
		*ToUe(Nums(World, TEXT("sun"))), *F(C25[3]), *F(C6_3[3]), *F(HorizonWeight), *F(C6_4[3]),
		*V3(Row(Frame, TEXT("c3"), 28)), *V3(Row(Frame, TEXT("c3"), 27)), *V3(C24), *F(C21[1]), *F(C3_14[0]));
	Code += FString::Printf(TEXT(
		"float4 w = lerp(Texture2DSampleBias(WAVE, WAVESampler, %s, -1), Texture2DSampleBias(WAVE, WAVESampler, %s, -1),\n"
		"                Texture2DSampleBias(WAVE, WAVESampler, %s, -1).x);\n"
		"float3 wave = pow(max(w.rgb, 0), %s) * diff;\n"
		"float bl = saturate(abs(saturate(th * %s + w.a - saturate(th * 4) + 1) - 0.5) * 2 + %s);\n"
		"float3 R = E - 2 * dot(N, E) * N;\n"   // reflected, read in the game's world x and y
		"float3 rc = lerp(%s, Texture2DSampleBias(REF, REFSampler, float2(-R.y * %s + 0.5, R.z * %s + 0.5), -1).rgb, %s);\n"
		"float3 wd = Texture2DSampleBias(WDEP, WDEPSampler, %s, -1).rgb;\n"
		"float3 refl = pow(max(lerp(rc, rc * wd, %s) * %s, 0), %s) * diff;\n"
		"float3 col = lerp(wave, lerp(under, refl, fres), bl) + (s2 * %s + s1 * %s) * %s;\n"
		"float fog = pow(saturate((dm - %s) * %s), %s) * %s * %s;\n"
		"float3 fogc = %s + hz * %s + sun * %s;\n"
		"Alpha = saturate(th * %s) * %s * %s;\n"
		"return lerp(col, fogc, fog);\n"),
		*L[5], *L[7], *L[8], *F(C3_23[3]), *F(C21[3]), *F(C23[2]),
		*V3(C26), *F(C22[0]), *F(C22[1]), *F(C22[2]), *L[0], *F(C22[3]), *V3(Colour), *F(C3_23[3]),
		*V3(Row(Frame, TEXT("c3"), 30)), *V3(Row(Frame, TEXT("c3"), 29)), *V3(C25),
		*F(C6_5[0]), *F(C6_5[1]), *F(C6_5[2]), *F(C6_5[3]), *F(C23[3]),
		*V3(Row(Frame, TEXT("c6"), 2)), *V3(C6_3), *V3(C6_4), *F(C21[2]), *F(Colour[3]), *F(C24[3]));
	UMaterialExpressionCustom* Sea = Custom(Code, CMOT_Float3,
		{{TEXT("WP"), WP}, {TEXT("T"), Time}, {TEXT("D"), Depth}, {TEXT("CV"), Cam},
		 {TEXT("SD0"), SceneDepth[0]}, {TEXT("SDR"), SceneDepth[1]}, {TEXT("SC0"), SceneColor[0]}, {TEXT("SCR"), SceneColor[1]},
		 {TEXT("REF"), Tex[0]}, {TEXT("WDEP"), Tex[1]}, {TEXT("NRM"), Tex[2]}, {TEXT("MASK"), Tex[3]}, {TEXT("WAVE"), Tex[4]}});
	FCustomOutput& Out = Sea->AdditionalOutputs.AddDefaulted_GetRef();
	Out.OutputName = TEXT("Alpha");
	Out.OutputType = CMOT_Float1;
	Sea->RebuildOutputs();

	Mat->BlendMode = BLEND_Translucent;
	Mat->SetShadingModel(MSM_Unlit);
	Mat->GetEditorOnlyData()->EmissiveColor.Connect(0, Sea);
	Mat->GetEditorOnlyData()->Opacity.Connect(1, Sea);
	Mat->PreEditChange(nullptr);
	Mat->PostEditChange();
	R.Material = Mat;
	return R;
#endif
}
