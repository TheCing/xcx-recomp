// The viewer (docs/xcx-unreal-bridge.md, "The viewer"): moves a camera and a leader capsule from each bridge sample,
// shows the enemy the recorder follows (an orange sphere 2 m above its feet, one proxy per track), and draws a ground grid and four landmarks around the place the leader stood when the scene began. Says on screen
// when no game is connected, when samples stop (stale) and while the game loads. Command-line options:
//
//   -XcxPid=<pid>                 live from that process (default: the first xcx.exe with a block)
//   -XcxReplay=<file.xbr>         play a recording instead; -XcxReplayRate=<r> (default 1)
//   -XcxShots=<dir>               screenshots, each with the sample it shows (<name>.xbr) and a line in shots.jsonl:
//     -XcxShotSeqs=<a,b,...>      replay: hold each of these samples in turn, shoot it, then quit
//     -XcxShotEvery=<s>           live: one shot every s seconds while the leader is loaded (-XcxShotCount=<n>)
//   -XcxFrameLog=<file.csv>       live: per frame the time, the sample drawn and its publish time
//   -XcxSeconds=<s>               quit after s seconds
//   -XcxMaxFps=<n>                frames a second at most (default 60: the GPU is shared with the game)
//   -XcxLit                       keep lighting and post-processing (by default both are off: flat colours, no
//                                 anti-aliasing, motion blur or exposure, so screenshots measure geometry)
//   -XcxNoText                    no status text
//   -XcxToGame                    live: each frame to the game's background block (XcxBackgroundOut.h), for a game
//                                 started with XCX_BRIDGE_BACKGROUND=share to draw under its interface; no status text
//                                 then (-XcxText keeps it); -XcxToGameLog=<file.csv>: the game's frame at each stage;
//                                 -XcxToGameNoWait: copies read back without waiting (a frame later)
//   -XcxPredict=<frames>          the camera moved this many game frames ahead along its motion (0: as the game drew it);
//                                 with -XcxToGame by default as many as the game shows the pictures late (SetCamera)
//   -XcxWorld=<file.xwa>          the game's world around a place (tools/xcx_world.py area): terrain and placed models
//                                 with their base colour textures; with -XcxSample, only the sample's sea is drawn.
//                                 -XcxWorldFlat: in the flat sample colours instead (sand for terrain, grey for props)
//   -XcxWorldCells=<dir>          the game's world cut into cells (tools/xcx_world.py cells), streamed around the camera:
//                                 -XcxWorldRadius=<m> (1500) the cells loaded, -XcxWorldBudget=<ms> (4) of building a
//                                 frame, -XcxWorldLog=<file.csv> a line per cell loaded or dropped; -XcxWorldFlat too
//   -XcxSample=<file.xsm>         a patch of the game's collision and its sea (tools/xcx_shoreline.py export), drawn in
//                                 flat colours at its place in the world: ground, rocks, the sea's surface and the
//                                 dark sea floor under it. The grid and the landmark spheres are left out while it is
//                                 shown.
//   -XcxSea=<dir>                 draw the sample's sea surface with the game's own water shader instead of a flat
//                                 colour (XcxSea.h; tools/xcx_shoreline.py sea makes the folder)
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "XcxBackgroundOut.h"
#include "XcxBridgeSource.h"
#include "XcxWorld.h"
#include "XcxViewerActor.generated.h"

class UCameraComponent;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;
class UMaterialInterface;
class UTexture;

UCLASS()
class XCXBRIDGEVIEWER_API AXcxViewerActor : public AActor
{
	GENERATED_BODY()

public:
	AXcxViewerActor();

	// The landmarks, as offsets in XCX metres from the anchor (the leader's position when the scene began), and their
	// colours. tools/xcx_viewer.py has the same table: +x red, -x green (the left/right pair), +y blue, +z yellow.
	static constexpr int32 NumLandmarks = 4;
	static const FVector3f LandmarkOffsets[NumLandmarks];
	static const FLinearColor LandmarkColors[NumLandmarks];

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void Tick(float DeltaSeconds) override;

private:
	UPROPERTY() TObjectPtr<UCameraComponent> Camera;
	UPROPERTY() TObjectPtr<USceneComponent> Leader;
	UPROPERTY() TArray<TObjectPtr<UStaticMeshComponent>> LeaderParts;
	UPROPERTY() TArray<TObjectPtr<UStaticMeshComponent>> Landmarks;
	UPROPERTY() TObjectPtr<UProceduralMeshComponent> Sample;
	UPROPERTY() TObjectPtr<USceneComponent> GameWorld;                 // -XcxWorld
	UPROPERTY() TArray<TObjectPtr<UObject>> WorldObjects;          // its meshes, materials and textures
	bool bWorldShown = false;
	TUniquePtr<XcxWorld::FStream> Stream;                          // -XcxWorldCells

	// The followed enemy's proxy: made for one track and removed when that track ends or another begins, so nothing
	// of an old track (a reused handle) carries over. EnemyLook is the colour it has: 0 none yet, 1 observed, 2 not
	// observed in this sample (its last observation), 3 depleted.
	UPROPERTY() TObjectPtr<UStaticMesh> SphereMesh;
	UPROPERTY() TObjectPtr<UStaticMeshComponent> Enemy;
	uint32 EnemyTrack = 0;
	int32 EnemyLook = 0;

	// The game's sea material and its textures (-XcxSea), and the colour of the sea floor it gives.
	UPROPERTY() TObjectPtr<UMaterialInterface> SeaMaterial;
	UPROPERTY() TArray<TObjectPtr<UTexture>> SeaTextures;
	FLinearColor SeaFloor = FLinearColor::Black;

	// The sample's colours by part (ground, rock, sea surface, sea floor); tools/xcx_shoreline.py classifies
	// screenshots by the first three.
	static const FLinearColor SampleColors[4];

	FXcxBridgeSource Source;
	TSharedPtr<FXcxBackgroundOut, ESPMode::ThreadSafe> ToGame;   // -XcxToGame
	FXcxSample Cur;
	FXcxBridgeSource::EState LastState = FXcxBridgeSource::EState::Failed;
	bool bSampleShown = false, bHaveSample = false, bHaveCamera = false, bAnchor = false, bText = true, bLit = false, bViewSet = false;
	uint64 AnchorSession = 0;
	uint32 AnchorScene = 0, AnchorPid = 0;
	FVector3f Anchor = FVector3f::ZeroVector;
	double StartTime = 0, QuitAfter = 0;
	// the camera's motion, for moving it ahead (SetCamera): the last new camera, in Unreal's space
	float Predict = -1;   // -XcxPredict; negative: the game's lateness with -XcxToGame, else none
	float Ahead = 0;      // the frames the camera drawn now was moved ahead by
	bool bPrevCam = false;
	uint64 PrevCamFrame = 0;
	uint32 PrevCamScene = 0;
	FVector PrevCamLoc = FVector::ZeroVector;
	FQuat PrevCamRot = FQuat::Identity;

	// screenshots
	FString ShotDir;
	TArray<uint64> ShotSeqs;
	int32 ShotIndex = 0, ShotWait = 0, ShotsTaken = 0, ShotCount = 0;
	double ShotEvery = 0, NextShot = 0;
	// frame log
	FString FrameLogPath;
	TArray<FString> FrameLog;
	double NextFlush = 0;

	UStaticMeshComponent* AddPart(const TCHAR* Name, const TCHAR* Mesh, USceneComponent* Parent);
	void Paint(UMeshComponent* Part, const FLinearColor& Color, int32 Section = 0);
	bool LoadSample(const FString& Path);
	UMaterialInterface* FlatMaterial(const FLinearColor& Color);
	void TakeSample(const FXcxSample& S);
	void SetCamera(const FXcxSample& S);
	void FindAnchor(const FXcxSample& S);
	void DrawGrid() const;
	void ShowEnemy(bool bShow);
	void ShowStatus(double Now) const;
	void Shoot(const FString& Name, double Now);
	void RunShots(double Now);
	void FlushFrameLog();
	bool ShadersCompiling();
	int32 ShaderBusy = 0, FramesSinceAnchor = 0;
	static uint64 NowNs();
};
