// A local player that draws with the game's own projection matrix (off-centre terms included) instead of one built
// from a field of view. The host project selects it with LocalPlayerClassName (tools/xcx_viewer.py writes that);
// without it the viewer falls back to the camera component's field of view and aspect ratio.
#pragma once

#include "CoreMinimal.h"
#include "Engine/LocalPlayer.h"
#include "XcxViewerLocalPlayer.generated.h"

UCLASS()
class XCXBRIDGEVIEWER_API UXcxViewerLocalPlayer : public ULocalPlayer
{
	GENERATED_BODY()

public:
	virtual bool GetProjectionData(FViewport* Viewport, FSceneViewProjectionData& ProjectionData,
		int32 StereoViewIndex = INDEX_NONE) const override;
};
