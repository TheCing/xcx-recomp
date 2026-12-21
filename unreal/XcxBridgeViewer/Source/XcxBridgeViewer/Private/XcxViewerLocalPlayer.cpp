#include "XcxViewerLocalPlayer.h"

#include "Engine/World.h"
#include "SceneView.h"
#include "XcxViewerSubsystem.h"

bool UXcxViewerLocalPlayer::GetProjectionData(FViewport* Viewport, FSceneViewProjectionData& Data,
	int32 StereoViewIndex) const
{
	if (!Super::GetProjectionData(Viewport, Data, StereoViewIndex)) return false;
	const UWorld* World = GetWorld();
	const UXcxViewerSubsystem* S = World ? World->GetSubsystem<UXcxViewerSubsystem>() : nullptr;
	if (!S || !S->Projection.bValid) return true;
	// Unreal's view space is x right, y up, z forward, with row vectors (clip = v * M) and reversed infinite depth.
	// The game's camera looks down -z with clip = P * v, x_ndc = (sx x + cx z) / -z: with depth d = -z that is
	// sx x / d - cx, which puts -cx in row 2.
	const FXcxProjection& P = S->Projection;
	Data.ProjectionMatrix = FMatrix(
		FPlane(P.Sx, 0, 0, 0),
		FPlane(0, P.Sy, 0, 0),
		FPlane(-P.Cx, -P.Cy, 0, 1),
		FPlane(0, 0, GNearClippingPlane, 0));
	return true;
}
