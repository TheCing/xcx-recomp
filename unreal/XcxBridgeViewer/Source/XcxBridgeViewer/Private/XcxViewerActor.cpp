#include "XcxViewerActor.h"

#include "Camera/CameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformFileManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ProceduralMeshComponent.h"
#include "ShaderCompiler.h"
#include "UObject/ConstructorHelpers.h"
#include "UnrealClient.h"
#include "XcxSea.h"
#include "XcxWorld.h"
#include "XcxViewerSubsystem.h"

using namespace XcxBridge;

const FVector3f AXcxViewerActor::LandmarkOffsets[NumLandmarks] = {
	{3, 0, 0}, {-3, 0, 0}, {0, 2.5f, 0}, {0, 0, 3}};
const FLinearColor AXcxViewerActor::LandmarkColors[NumLandmarks] = {
	{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}};
// sand, grey stone, sea, sea floor: apart from each other and from the capsule's and the landmarks' colours
const FLinearColor AXcxViewerActor::SampleColors[4] = {
	{0.75f, 0.62f, 0.35f}, {0.25f, 0.25f, 0.25f}, {0.0f, 0.18f, 0.35f}, {0.0f, 0.02f, 0.05f}};

namespace
{
	const FLinearColor CapsuleColor(1, 0, 1);   // magenta
	const FLinearColor NoseColor(0, 1, 1);      // cyan: 0.6 m in front of the leader at 1.2 m, shows the facing
	constexpr float LandmarkRadius = 0.2f, CapsuleRadius = 0.35f, CapsuleHeight = 1.8f, NoseRadius = 0.1f;
	constexpr float NoseAhead = 0.6f, NoseHeight = 1.2f;
	// The enemy's sphere (tools/xcx_viewer.py ENEMY_HEAD; ORANGE_GREEN tells it from red by hue): orange while observed and alive, dark while
	// only its last observation is known, grey once depleted. The dim colours fail the measured orange on purpose:
	// tools/xcx_viewer.py measures only the observed case.
	const FLinearColor EnemyColors[4] = {{0, 0, 0}, {1, 0.2f, 0}, {0.3f, 0.06f, 0}, {0.3f, 0.3f, 0.3f}};
	constexpr float EnemyHead = 2.0f, EnemyRadius = 0.3f;

	FString Fmt3(const FVector3f& V) { return FString::Printf(TEXT("%.3f %.3f %.3f"), V.X, V.Y, V.Z); }
}

AXcxViewerActor::AXcxViewerActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Camera->SetupAttachment(RootComponent);
	Camera->SetUsingAbsoluteLocation(true);
	Camera->SetUsingAbsoluteRotation(true);
	Camera->bConstrainAspectRatio = true;
	Leader = CreateDefaultSubobject<USceneComponent>(TEXT("Leader"));
	Leader->SetupAttachment(RootComponent);
	Leader->SetUsingAbsoluteLocation(true);
	Leader->SetUsingAbsoluteRotation(true);
	// The capsule: a cylinder and two half-buried spheres (the engine's basic shapes: 100 cm across, centred). In the
	// leader's frame x is forward, z up, the origin at the feet.
	const float R = CapsuleRadius * 100, H = CapsuleHeight * 100;
	UStaticMeshComponent* Body = AddPart(TEXT("Body"), TEXT("/Engine/BasicShapes/Cylinder.Cylinder"), Leader);
	Body->SetRelativeLocation(FVector(0, 0, H / 2));
	Body->SetRelativeScale3D(FVector(2 * R / 100, 2 * R / 100, (H - 2 * R) / 100));
	for (int32 I = 0; I < 2; I++)
	{
		UStaticMeshComponent* Cap = AddPart(I ? TEXT("Top") : TEXT("Bottom"), TEXT("/Engine/BasicShapes/Sphere.Sphere"), Leader);
		Cap->SetRelativeLocation(FVector(0, 0, I ? H - R : R));
		Cap->SetRelativeScale3D(FVector(2 * R / 100));
	}
	UStaticMeshComponent* Nose = AddPart(TEXT("Nose"), TEXT("/Engine/BasicShapes/Sphere.Sphere"), Leader);
	Nose->SetRelativeLocation(FVector(NoseAhead * 100, 0, NoseHeight * 100));
	Nose->SetRelativeScale3D(FVector(2 * NoseRadius));
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Sphere(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (Sphere.Succeeded()) SphereMesh = Sphere.Object;
	for (int32 I = 0; I < NumLandmarks; I++)
	{
		UStaticMeshComponent* L = AddPart(*FString::Printf(TEXT("Landmark%d"), I), TEXT("/Engine/BasicShapes/Sphere.Sphere"), RootComponent);
		L->SetUsingAbsoluteLocation(true);
		L->SetRelativeScale3D(FVector(2 * LandmarkRadius));
		Landmarks.Add(L);
	}
}

UStaticMeshComponent* AXcxViewerActor::AddPart(const TCHAR* Name, const TCHAR* Mesh, USceneComponent* Parent)
{
	UStaticMeshComponent* C = CreateDefaultSubobject<UStaticMeshComponent>(Name);
	C->SetupAttachment(Parent);
	ConstructorHelpers::FObjectFinder<UStaticMesh> Found(Mesh);
	if (Found.Succeeded()) C->SetStaticMesh(Found.Object);
	// A proxy only: no collision, physics, gravity or shadows.
	C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetSimulatePhysics(false);
	C->SetEnableGravity(false);
	C->SetCastShadow(false);
	C->SetHiddenInGame(true);
	if (Parent == Leader) LeaderParts.Add(C);
	return C;
}

UMaterialInterface* AXcxViewerActor::FlatMaterial(const FLinearColor& Color)
{
	static UMaterialInterface* Shape =
		LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	UMaterialInstanceDynamic* M = Shape ? UMaterialInstanceDynamic::Create(Shape, this) : nullptr;
	if (M)
	{
		M->SetVectorParameterValue(TEXT("Color"), Color);
		WorldObjects.Add(M);
	}
	return M;
}

void AXcxViewerActor::Paint(UMeshComponent* Part, const FLinearColor& Color, int32 Section)
{
	// The basic shapes come with the engine's default material, which has no colour; BasicShapeMaterial's "Color"
	// parameter is its base colour.
	static UMaterialInterface* Shape =
		LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	if (!Shape)
	{
		UE_LOG(LogTemp, Warning, TEXT("xcx viewer: no /Engine/BasicShapes/BasicShapeMaterial; the markers stay grey"));
		return;
	}
	if (UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(Shape, this))
	{
		M->SetVectorParameterValue(TEXT("Color"), Color);
		Part->SetMaterial(Section, M);
	}
}

bool AXcxViewerActor::ShadersCompiling()
{
	if (GShaderCompilingManager && GShaderCompilingManager->IsCompiling())
	{
		ShaderBusy = 30;   // and some frames after, for the last materials to be picked up
		return true;
	}
	return ShaderBusy > 0 && --ShaderBusy > 0;
}

uint64 AXcxViewerActor::NowNs()
{
	// The game's clock: QueryPerformanceCounter in nanoseconds (runtime/platform/win32.c plat_now_ns), which is what
	// FPlatformTime::Cycles64 counts on Windows.
	return (uint64)((double)FPlatformTime::Cycles64() * FPlatformTime::GetSecondsPerCycle64() * 1e9);
}

void AXcxViewerActor::BeginPlay()
{
	Super::BeginPlay();
	for (int32 I = 0; I < LeaderParts.Num(); I++) Paint(LeaderParts[I], I == LeaderParts.Num() - 1 ? NoseColor : CapsuleColor);
	for (int32 I = 0; I < NumLandmarks; I++) Paint(Landmarks[I], LandmarkColors[I]);

	const TCHAR* Cmd = FCommandLine::Get();
	StartTime = FPlatformTime::Seconds();
	bText = !FParse::Param(Cmd, TEXT("XcxNoText"));
	bLit = FParse::Param(Cmd, TEXT("XcxLit"));
	if (FParse::Param(Cmd, TEXT("XcxToGame")))
	{
		ToGame = MakeShared<FXcxBackgroundOut, ESPMode::ThreadSafe>();
		FParse::Value(Cmd, TEXT("XcxToGameLog="), ToGame->LogPath);
		ToGame->bWait = !FParse::Param(Cmd, TEXT("XcxToGameNoWait"));
		bText = FParse::Param(Cmd, TEXT("XcxText"));   // the status lines would be drawn under the game's interface
	}
	FParse::Value(Cmd, TEXT("XcxPredict="), Predict);
	double Seconds = 0;
	if (FParse::Value(Cmd, TEXT("XcxSeconds="), Seconds) && Seconds > 0) QuitAfter = StartTime + Seconds;
	FString Replay;
	if (FParse::Value(Cmd, TEXT("XcxReplay="), Replay))
	{
		double Rate = 1;
		FParse::Value(Cmd, TEXT("XcxReplayRate="), Rate);
		if (!Source.OpenReplay(Replay, Rate))
		{
			UE_LOG(LogTemp, Error, TEXT("xcx viewer: %s"), *Source.LastError());
		}
		else
		{
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: replaying %d samples from %s"), Source.ReplaySamples().Num(), *Replay);
		}
	}
	else
	{
		uint32 Pid = 0;
		FParse::Value(Cmd, TEXT("XcxPid="), Pid);
		Source.OpenLive(Pid);
	}
	if (FParse::Value(Cmd, TEXT("XcxShots="), ShotDir))
	{
		IFileManager::Get().MakeDirectory(*ShotDir, true);
		FString Seqs;
		if (FParse::Value(Cmd, TEXT("XcxShotSeqs="), Seqs, false))
		{
			TArray<FString> Parts;
			Seqs.ParseIntoArray(Parts, TEXT(","));
			for (const FString& P : Parts) ShotSeqs.Add(FCString::Strtoui64(*P, nullptr, 10));
		}
		FParse::Value(Cmd, TEXT("XcxShotEvery="), ShotEvery);
		FParse::Value(Cmd, TEXT("XcxShotCount="), ShotCount);
	}
	// The viewer and the game share the GPU: drawn as fast as it can, this nearly empty scene runs at hundreds of
	// frames a second and slows the game (to 12 updates a second in one live run). The game publishes one sample per
	// update, about 60 a second, so more than 60 frames show nothing new.
	float MaxFps = 60;
	FParse::Value(Cmd, TEXT("XcxMaxFps="), MaxFps);
	if (GEngine && MaxFps > 0) GEngine->SetMaxFPS(MaxFps);
	FString SeaDir;
	if (FParse::Value(Cmd, TEXT("XcxSea="), SeaDir))
	{
		XcxSea::FResult Sea = XcxSea::Build(this, SeaDir);
		if (Sea.Material)
		{
			SeaMaterial = Sea.Material;
			SeaTextures.Append(Sea.Textures);
			SeaFloor = Sea.Deep;
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: the game's sea material from %s"), *SeaDir);
		}
		else
		{
			UE_LOG(LogTemp, Error, TEXT("xcx viewer: no sea material: %s"), *Sea.Error);
		}
	}
	FString WorldPath;
	if (FParse::Value(Cmd, TEXT("XcxWorld="), WorldPath))
	{
		const bool bFlat = FParse::Param(Cmd, TEXT("XcxWorldFlat"));
		XcxWorld::FResult W = XcxWorld::Load(this, WorldPath, [this](const FLinearColor& C) { return FlatMaterial(C); },
			bFlat ? SampleColors : nullptr);
		if (!W.Root)
			UE_LOG(LogTemp, Error, TEXT("xcx viewer: no world drawn from %s: %s"), *WorldPath, *W.Error)
		else
		{
			GameWorld = W.Root;
			WorldObjects.Append(W.Keep);
			GameWorld->SetHiddenInGame(true, true);
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: world %s: %d meshes, %d placed, %d triangles, %d materials, %d "
				"textures%s, built in %.2f s"), *WorldPath, W.Meshes, W.Instances, W.Triangles, W.Materials, W.Textures,
				bFlat ? TEXT(" (flat colours)") : TEXT(""), W.Seconds);
		}
	}
	FString CellsDir;
	if (!GameWorld && FParse::Value(Cmd, TEXT("XcxWorldCells="), CellsDir))
	{
		const bool bFlat = FParse::Param(Cmd, TEXT("XcxWorldFlat"));
		USceneComponent* Root = NewObject<USceneComponent>(this, TEXT("World"));
		Root->SetupAttachment(GetRootComponent());
		Root->RegisterComponent();
		Root->SetHiddenInGame(true, true);
		Stream = MakeUnique<XcxWorld::FStream>();
		double Ms = 1000 * Stream->Budget;
		FParse::Value(Cmd, TEXT("XcxWorldRadius="), Stream->Radius);
		FParse::Value(Cmd, TEXT("XcxWorldBudget="), Ms);
		Stream->Budget = Ms / 1000;
		FParse::Value(Cmd, TEXT("XcxWorldLog="), Stream->LogPath);
		FString Error;
		if (Stream->Open(this, Root, CellsDir, bFlat ? SampleColors : nullptr,
				[this](const FLinearColor& C) { return FlatMaterial(C); }, Error))
		{
			GameWorld = Root;
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: world cells %s: %d cells, loaded within %.0f m of the camera, %.1f ms "
				"of building a frame%s; memory in use %.0f MB"), *CellsDir, Stream->NumCells(), Stream->Radius,
				1000 * Stream->Budget, bFlat ? TEXT(" (flat colours)") : TEXT(""),
				FPlatformMemory::GetStats().UsedPhysical / 1048576.0);
		}
		else
		{
			UE_LOG(LogTemp, Error, TEXT("xcx viewer: no world drawn from %s: %s"), *CellsDir, *Error);
			Stream.Reset();
			Root->DestroyComponent();
		}
	}
	FString SamplePath;
	if (FParse::Value(Cmd, TEXT("XcxSample="), SamplePath) && !LoadSample(SamplePath))
	{
		UE_LOG(LogTemp, Error, TEXT("xcx viewer: no sample drawn from %s"), *SamplePath);
	}
	FParse::Value(Cmd, TEXT("XcxFrameLog="), FrameLogPath);
	if (!FrameLogPath.IsEmpty())
		FFileHelper::SaveStringToFile(TEXT("tick_ns,seq,publish_ns,update,frame\n"), *FrameLogPath);
}

void AXcxViewerActor::EndPlay(const EEndPlayReason::Type Reason)
{
	FlushFrameLog();
	if (ToGame) ToGame->Stop();
	if (Stream)
	{
		Stream->Stop();
		const FPlatformMemoryStats Mem = FPlatformMemory::GetStats();
		UE_LOG(LogTemp, Display, TEXT("xcx viewer: world cells: %s; memory in use %.0f MB, at most %.0f MB"),
			*Stream->Summary(), Mem.UsedPhysical / 1048576.0, Mem.PeakUsedPhysical / 1048576.0);
		Stream.Reset();
	}
	Super::EndPlay(Reason);
}

void AXcxViewerActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const double Now = FPlatformTime::Seconds();
	UWorld* World = GetWorld();
	if (!bViewSet && GEngine && GEngine->GameViewport)
	{
		// Flat colours and no post-processing: no anti-aliasing, motion blur, exposure or tone curve to move or blur an
		// edge. -XcxLit keeps the normal look.
		if (!bLit)
		{
			GEngine->GameViewport->ConsoleCommand(TEXT("viewmode unlit"));
			GEngine->GameViewport->ConsoleCommand(TEXT("showflag.postprocessing 0"));
		}
		bViewSet = true;
	}
	if (APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
		if (PC->GetViewTarget() != this) PC->SetViewTarget(this);

	if (!ShotSeqs.IsEmpty()) RunShots(Now);
	FXcxSample S;
	if (Source.Tick(Now, S)) TakeSample(S);

	const FXcxBridgeSource::EState State = Source.GetState();
	if (State != LastState)   // each change of state in the log too: no game, live, stale, replay
	{
		UE_LOG(LogTemp, Display, TEXT("xcx viewer: state: %s%s"), *Source.Describe(),
			bHaveSample ? *FString::Printf(TEXT(" (last sample seq %llu)"), Cur.Seq) : TEXT(""));
		LastState = State;
	}
	const bool bGone = State == FXcxBridgeSource::EState::NoGame || State == FXcxBridgeSource::EState::Stale;
	const bool bLoaded = bHaveSample && Cur.Has(XBR_LOADED);
	const bool bShowLeader = !bGone && bLoaded && Cur.Has(XBR_LEADER);
	Leader->SetHiddenInGame(!bShowLeader, true);
	const bool bMarkers = bAnchor && bLoaded && !bGone && !Sample && !GameWorld;
	for (UStaticMeshComponent* L : Landmarks) L->SetHiddenInGame(!bMarkers);
	if (bMarkers) DrawGrid();
	ShowEnemy(!bGone && bLoaded);
	if (Sample)
	{
		const bool bShow = bLoaded && !bGone;
		if (bShow != bSampleShown) Sample->SetHiddenInGame(!bShow), bSampleShown = bShow, FramesSinceAnchor = 0;
	}
	if (GameWorld)
	{
		const bool bShow = bLoaded && !bGone;
		if (bShow != bWorldShown) GameWorld->SetHiddenInGame(!bShow, true), bWorldShown = bShow, FramesSinceAnchor = 0;
		// the cells around the camera, in the game's metres (XcxBridgeSample.h: Unreal = 100 * (z, -x, y))
		if (Stream && bShow)
		{
			const FVector C = Camera->GetComponentLocation();
			Stream->Tick(-C.Y / 100, C.X / 100);
		}
	}
	ShowStatus(Now);

	if (!FrameLogPath.IsEmpty() && bHaveSample && State == FXcxBridgeSource::EState::Live)
	{
		FrameLog.Add(FString::Printf(TEXT("%llu,%llu,%llu,%llu,%llu"), NowNs(), Cur.Seq, Source.PublishNs(), Cur.Update, Cur.Frame));
		if (Now > NextFlush) FlushFrameLog(), NextFlush = Now + 2;
	}
	FramesSinceAnchor = bAnchor ? FramesSinceAnchor + 1 : 0;
	// Not in the first frames after the landmarks are placed: a shown or moved component reaches the renderer a
	// frame later.
	if (!ShotDir.IsEmpty() && ShotEvery > 0 && Now >= NextShot && bShowLeader && bHaveCamera && FramesSinceAnchor > 10 &&
		!ShadersCompiling() &&
		(!ShotCount || ShotsTaken < ShotCount))
	{
		Shoot(FString::Printf(TEXT("live_%llu"), Cur.Seq), Now);
		NextShot = Now + ShotEvery;
	}
	// the camera drawn in this frame, for the game to tell how old the picture is when it draws it
	if (ToGame)
		ToGame->SetFrame(State == FXcxBridgeSource::EState::Live || State == FXcxBridgeSource::EState::Stale
				? Source.AttachedPid() : 0,
			Cur.Frame, State == FXcxBridgeSource::EState::Live && bLoaded && bHaveCamera, Ahead);
	if (QuitAfter > 0 && Now > QuitAfter)
	{
		FlushFrameLog();
		FPlatformMisc::RequestExit(false);
	}
}

bool AXcxViewerActor::LoadSample(const FString& Path)
{
	// tools/xcx_shoreline.py writes it: "XSM1", u32 version 1, f32 sea height, u32 parts; per part u32 kind (0 ground,
	// 1 rock, 2 sea surface, 3 sea floor), u32 triangles, 9 f32 a triangle (XCX metres).
	TArray<uint8> B;
	if (!FFileHelper::LoadFileToArray(B, *Path)) return false;
	int64 O = 0;
	auto U32 = [&](uint32& V) { if (O + 4 > B.Num()) return false; FMemory::Memcpy(&V, B.GetData() + O, 4); O += 4; return true; };
	auto F32 = [&](float& V) { if (O + 4 > B.Num()) return false; FMemory::Memcpy(&V, B.GetData() + O, 4); O += 4; return true; };
	uint32 Version = 0, Parts = 0;
	float Sea = 0;
	if (B.Num() < 16 || FMemory::Memcmp(B.GetData(), "XSM1", 4) != 0) return false;
	O = 4;
	if (!U32(Version) || Version != 1 || !F32(Sea) || !U32(Parts) || Parts > 16) return false;
	Sample = NewObject<UProceduralMeshComponent>(this, TEXT("Sample"));
	Sample->SetupAttachment(RootComponent);
	Sample->RegisterComponent();
	Sample->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Sample->SetCastShadow(false);
	int32 Total = 0;
	for (uint32 P = 0; P < Parts; P++)
	{
		uint32 Kind = 0, N = 0;
		if (!U32(Kind) || !U32(N) || Kind > 3 || O + (int64)N * 36 > B.Num()) return false;
		if (GameWorld && Kind < 2)   // the world has the drawn ground and rocks: the sample gives only its sea
		{
			O += (int64)N * 36;
			continue;
		}
		TArray<FVector> V;
		TArray<int32> T;
		V.Reserve(N * 3);
		T.Reserve(N * 6);
		for (uint32 I = 0; I < N; I++)
		{
			for (int32 K = 0; K < 3; K++)
			{
				float X, Y, Z;
				F32(X), F32(Y), F32(Z);
				V.Add(ToUnreal(FVector3f(X, Y, Z)));
			}
			// both windings: the change of basis mirrors, and nothing here needs a back face culled
			const int32 A = I * 3;
			T.Append({A, A + 1, A + 2, A, A + 2, A + 1});
		}
		Sample->CreateMeshSection_LinearColor(P, V, T, {}, {}, {}, {}, false);
		if (Kind == 2 && SeaMaterial)
			Sample->SetMaterial(P, SeaMaterial);
		else
			Paint(Sample, Kind == 3 && SeaMaterial ? SeaFloor : SampleColors[Kind], P);
		Total += N;
	}
	Sample->SetHiddenInGame(true);
	UE_LOG(LogTemp, Display, TEXT("xcx viewer: sample %s: %d triangles in %u parts, sea at %.3f"), *Path, Total, Parts, Sea);
	return true;
}

void AXcxViewerActor::TakeSample(const FXcxSample& S)
{
	// A new process, session or scene: the old anchor and proxies mean nothing there.
	if (!bHaveSample || S.Session != Cur.Session || S.Scene != Cur.Scene || Source.AttachedPid() != AnchorPid) bAnchor = false;
	AnchorPid = Source.AttachedPid();
	Cur = S;
	bHaveSample = true;
	FindAnchor(S);
	if (S.Has(XBR_CAMERA)) SetCamera(S);
	if (S.Has(XBR_LEADER))
	{
		Leader->SetWorldLocationAndRotation(ToUnreal(S.Pos), FRotator(0, FacingToYaw(S.Facing), 0));
	}
	if (bAnchor)
		for (int32 I = 0; I < NumLandmarks; I++) Landmarks[I]->SetWorldLocation(ToUnreal(Anchor + LandmarkOffsets[I]));
}

// The anchor: where the leader stood in the first loaded sample of this session and scene. A replay looks it up in
// the file, so a held sample gets the same anchor as when played through; live, it is the first such sample seen.
void AXcxViewerActor::FindAnchor(const FXcxSample& S)
{
	if (bAnchor) return;
	auto Usable = [](const FXcxSample& X) { return X.Has(XBR_LOADED | XBR_LEADER); };
	const FXcxSample* Found = nullptr;
	for (const FXcxSample& X : Source.ReplaySamples())
		if (X.Session == S.Session && X.Scene == S.Scene && Usable(X))
		{
			Found = &X;
			break;
		}
	if (!Found && Usable(S)) Found = &S;
	if (!Found) return;
	Anchor = Found->Pos;
	AnchorSession = S.Session;
	AnchorScene = S.Scene;
	bAnchor = true;
	UE_LOG(LogTemp, Display, TEXT("xcx viewer: scene %u anchor %s (seq %llu)"), S.Scene, *Fmt3(Anchor), Found->Seq);
}

void AXcxViewerActor::SetCamera(const FXcxSample& S)
{
	// world to view rows 0-2 of [R | t]: the camera sits at -R^T t, looks down -row 2, row 1 is up
	// (runtime/world_probe.c cam_read; tools/xcx_bridge_read.py Sample.camera).
	const float* V = S.View;
	FVector3f C, Fwd(-V[8], -V[9], -V[10]), Up(V[4], V[5], V[6]);
	for (int32 J = 0; J < 3; J++) C[J] = -(V[0 + J] * V[3] + V[4 + J] * V[7] + V[8 + J] * V[11]);
	const FVector F = ToUnrealDir(Fwd).GetSafeNormal(), U = ToUnrealDir(Up).GetSafeNormal();
	if (F.IsNearlyZero() || U.IsNearlyZero()) return;
	// The basis change flips handedness, and that keeps screen right: Unreal's right (up x forward) is the game's
	// camera right (row 0) carried over.
	FVector Loc = ToUnreal(C);
	FQuat Rot = FRotationMatrix::MakeFromXZ(F, U).ToQuat();
	// Moved ahead: the picture reaches the game some frames after the camera it was drawn with, so the camera goes
	// that far further along its motion between the last two new cameras (turn and travel per frame, kept up). Measured
	// on a recording (tools/xcx_background_lag.py --simulate) this leaves a median 1.6 px of the 36 px a turn moves the
	// scene in two frames. Not across a scene change, a gap of more than four frames or a jump of over 3 m a frame.
	const bool bNew = !S.Has(XBR_CAM_REPEAT) && (!bPrevCam || S.Frame != PrevCamFrame);
	if (!bNew && bHaveCamera) return;   // the same camera again: it stays as it was drawn, moved ahead or not
	const float K = Predict >= 0 ? Predict : ToGame ? ToGame->Lateness() : 0;
	Ahead = 0;
	if (bNew && bPrevCam && K > 0 && S.Scene == PrevCamScene && S.Frame > PrevCamFrame && S.Frame - PrevCamFrame <= 4)
	{
		const float T = K / (float)(S.Frame - PrevCamFrame);
		const FVector Step = Loc - PrevCamLoc;
		if (Step.Size() < 300 * (S.Frame - PrevCamFrame))
		{
			FVector Axis;
			float Angle;
			(Rot * PrevCamRot.Inverse()).GetNormalized().ToAxisAndAngle(Axis, Angle);
			if (Angle > PI) Angle -= 2 * PI;
			const FVector Loc2 = Loc + Step * T;
			const FQuat Rot2 = FQuat(Axis, Angle * T) * Rot;
			PrevCamLoc = Loc, PrevCamRot = Rot;
			Loc = Loc2, Rot = Rot2, Ahead = K;
		}
	}
	if (bNew)
	{
		if (Ahead == 0) PrevCamLoc = Loc, PrevCamRot = Rot;
		PrevCamFrame = S.Frame, PrevCamScene = S.Scene, bPrevCam = true;
	}
	Camera->SetWorldLocationAndRotation(Loc, Rot.Rotator());

	// The image the player sees has camera up at the top and camera right on the right whatever the signs of the
	// projection's scale terms (a render target drawn upside down is flipped back later), so the scales are taken
	// as magnitudes and the off-centre terms follow the same flips.
	const float Sx = S.Proj[0], Cx = S.Proj[2], Sy = S.Proj[5], Cy = S.Proj[6];
	if (!Sx || !Sy) return;
	FXcxProjection P;
	P.bValid = true;
	P.Sx = FMath::Abs(Sx), P.Sy = FMath::Abs(Sy);
	P.Cx = FMath::Sign(Sx) * Cx, P.Cy = FMath::Sign(Sy) * Cy;
	Camera->FieldOfView = FMath::RadiansToDegrees(2 * FMath::Atan(1 / P.Sx));
	Camera->AspectRatio = P.Sy / P.Sx;
	if (UXcxViewerSubsystem* Sub = GetWorld()->GetSubsystem<UXcxViewerSubsystem>()) Sub->Projection = P;
	bHaveCamera = true;
}

void AXcxViewerActor::ShowEnemy(bool bShow)
{
	// The track the current sample follows; none in its last sample (gone), so the proxy goes with it.
	const uint32 Track = bHaveSample && Cur.EnemyTrack && !Cur.EnemyHas(XBE_GONE) ? Cur.EnemyTrack : 0;
	if (Track != EnemyTrack)
	{
		if (Enemy)
		{
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: enemy track %u: proxy removed (seq %llu)"), EnemyTrack, Cur.Seq);
			Enemy->DestroyComponent();
			Enemy = nullptr;
		}
		EnemyTrack = Track;
		EnemyLook = 0;
		if (Track)
		{
			Enemy = NewObject<UStaticMeshComponent>(this, *FString::Printf(TEXT("EnemyTrack%u"), Track));
			Enemy->SetupAttachment(RootComponent);
			Enemy->SetUsingAbsoluteLocation(true);
			Enemy->SetStaticMesh(SphereMesh);
			Enemy->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Enemy->SetCastShadow(false);
			Enemy->SetRelativeScale3D(FVector(2 * EnemyRadius));
			Enemy->RegisterComponent();
			UE_LOG(LogTemp, Display, TEXT("xcx viewer: enemy track %u: proxy made (seq %llu, handle %08x)"), Track,
				Cur.Seq, Cur.EnemyHandle);
		}
	}
	if (!Enemy) return;
	const int32 Look = Cur.EnemyHas(XBE_DEPLETED) ? 3 : Cur.EnemyHas(XBE_SEEN) ? 1 : 2;
	if (Look != EnemyLook) Paint(Enemy, EnemyColors[Look]), EnemyLook = Look;
	const FVector3f Head = Cur.EnemyPos + FVector3f(0, EnemyHead, 0);
	Enemy->SetWorldLocation(ToUnreal(Head));
	Enemy->SetHiddenInGame(!bShow);
	// A thin line down to its feet, in a dull brown that no measured colour accepts (in the sphere's own orange, its
	// edges passed as red and pulled the red landmark's centroid off by up to 60 px).
	if (bShow) DrawDebugLine(GetWorld(), ToUnreal(Cur.EnemyPos), ToUnreal(Head), FColor(120, 90, 40), false, -1, 0, 0);
}

void AXcxViewerActor::DrawGrid() const
{
	// 1 m squares over 40 m around the anchor, in the anchor's horizontal plane; every fifth line brighter.
	const UWorld* World = GetWorld();
	constexpr int32 Half = 20;
	for (int32 I = -Half; I <= Half; I++)
	{
		const FColor Color = I % 5 ? FColor(70, 70, 70) : FColor(130, 130, 130);
		const float D = (float)I;
		DrawDebugLine(World, ToUnreal(Anchor + FVector3f(D, 0, -Half)), ToUnreal(Anchor + FVector3f(D, 0, Half)), Color, false, -1, 0, 0);
		DrawDebugLine(World, ToUnreal(Anchor + FVector3f(-Half, 0, D)), ToUnreal(Anchor + FVector3f(Half, 0, D)), Color, false, -1, 0, 0);
	}
}

void AXcxViewerActor::ShowStatus(double Now) const
{
	if (!bText || !GEngine) return;
	const FColor W = FColor::White;
	GEngine->AddOnScreenDebugMessage(9001, 1.f, W, Source.Describe());
	if (!bHaveSample)
	{
		GEngine->AddOnScreenDebugMessage(9002, 1.f, W, TEXT(""));
		GEngine->AddOnScreenDebugMessage(9003, 1.f, W, TEXT(""));
		GEngine->AddOnScreenDebugMessage(9004, 1.f, W, TEXT(""));
		return;
	}
	FString Line = FString::Printf(TEXT("seq %llu  update %llu  frame %llu  scene %u  zone %u  build %s%s"), Cur.Seq,
		Cur.Update, Cur.Frame, Cur.Scene, Cur.Zone, *Cur.Build, Cur.Has(XBR_LOADED) ? TEXT("") : TEXT("  (loading)"));
	if (Source.GetState() == FXcxBridgeSource::EState::Live || Source.GetState() == FXcxBridgeSource::EState::Stale)
		Line += FString::Printf(TEXT("  age %.1f ms  turned down %llu  missed %llu"),
			(double)(NowNs() - Source.PublishNs()) / 1e6, Source.TurnedDown(), Source.Missed());
	GEngine->AddOnScreenDebugMessage(9002, 1.f, W, Line);
	GEngine->AddOnScreenDebugMessage(9003, 1.f, W, FString::Printf(TEXT("leader %s facing %.1f  anchor %s"),
		*Fmt3(Cur.Pos), Cur.Facing, bAnchor ? *Fmt3(Anchor) : TEXT("none")));
	const uint32 F = Cur.EnemyFlags;
	GEngine->AddOnScreenDebugMessage(9004, 1.f, W, Cur.EnemyTrack
		? FString::Printf(TEXT("enemy track %u  handle %08x  at %s%s%s%s"), Cur.EnemyTrack, Cur.EnemyHandle,
			*Fmt3(Cur.EnemyPos), F & XBE_SEEN ? TEXT("") : TEXT("  (not seen)"), F & XBE_DEPLETED ? TEXT("  depleted") : TEXT(""),
			F & XBE_GONE ? TEXT("  gone") : TEXT(""))
		: FString(TEXT("no enemy followed")));
}

void AXcxViewerActor::Shoot(const FString& Name, double Now)
{
	const FString Png = FPaths::ConvertRelativePathToFull(ShotDir / Name + TEXT(".png"));
	const FString Raw = FPaths::ConvertRelativePathToFull(ShotDir / Name + TEXT(".xbr"));
	FScreenshotRequest::RequestScreenshot(Png, false, false);
	FFileHelper::SaveArrayToFile(TArrayView<const uint8>(Cur.Raw, Cur.Bytes), *Raw);
	FIntPoint Size(0, 0);
	if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport) Size = GEngine->GameViewport->Viewport->GetSizeXY();
	const FString Line = FString::Printf(
		TEXT("{\"png\": \"%s\", \"sample\": \"%s\", \"seq\": %llu, \"anchor\": [%.6f, %.6f, %.6f], \"has_anchor\": %s, ")
		TEXT("\"width\": %d, \"height\": %d, \"tick_ns\": %llu, \"publish_ns\": %llu}\n"),
		*Png.Replace(TEXT("\\"), TEXT("/")), *Raw.Replace(TEXT("\\"), TEXT("/")), Cur.Seq, Anchor.X, Anchor.Y, Anchor.Z,
		bAnchor ? TEXT("true") : TEXT("false"), Size.X, Size.Y, NowNs(), Source.PublishNs());
	FFileHelper::SaveStringToFile(Line, *(ShotDir / TEXT("shots.jsonl")), FFileHelper::EEncodingOptions::AutoDetect,
		&IFileManager::Get(), FILEWRITE_Append);
	ShotsTaken++;
	UE_LOG(LogTemp, Display, TEXT("xcx viewer: shot %s (seq %llu)"), *Png, Cur.Seq);
}

// Replay shots: hold each listed sample for some frames (the camera and the proxies settle, the screenshot request is
// served the frame after it is made), shoot it, then move on; quit after the last.
void AXcxViewerActor::RunShots(double Now)
{
	constexpr int32 Settle = 8, Drain = 8;
	// While shaders compile, Unreal draws with its grey stand-in material: no colours to measure. Wait for them.
	if (ShadersCompiling()) return;
	if (ShotIndex >= ShotSeqs.Num())
	{
		if (++ShotWait > Drain)
		{
			FFileHelper::SaveStringToFile(TEXT("done\n"), *(ShotDir / TEXT("done.txt")));
			FPlatformMisc::RequestExit(false);
		}
		return;
	}
	if (ShotWait == 0 && !Source.Hold(ShotSeqs[ShotIndex]))
	{
		UE_LOG(LogTemp, Error, TEXT("xcx viewer: the replay has no sample %llu"), ShotSeqs[ShotIndex]);
		ShotIndex++;
		return;
	}
	if (++ShotWait == Settle) Shoot(FString::Printf(TEXT("shot_%llu"), ShotSeqs[ShotIndex]), Now);
	if (ShotWait >= Settle + Drain)
	{
		ShotIndex++;
		ShotWait = 0;
	}
}

void AXcxViewerActor::FlushFrameLog()
{
	if (FrameLogPath.IsEmpty() || FrameLog.IsEmpty()) return;
	FFileHelper::SaveStringToFile(FString::Join(FrameLog, TEXT("\n")) + TEXT("\n"), *FrameLogPath,
		FFileHelper::EEncodingOptions::AutoDetect, &IFileManager::Get(), FILEWRITE_Append);
	FrameLog.Reset();
}
