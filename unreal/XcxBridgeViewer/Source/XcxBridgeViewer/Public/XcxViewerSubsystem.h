// Starts the viewer in every game world (the host project's only purpose; -XcxViewerOff skips it) and holds the
// projection the viewer's local player draws with (XcxViewerLocalPlayer.h).
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "XcxViewerSubsystem.generated.h"

// The game's projection as the displayed image sees it: camera right is screen right, camera up is screen up.
struct FXcxProjection
{
	bool bValid = false;
	double Sx = 1, Sy = 1, Cx = 0, Cy = 0;   // x_ndc = Sx * x / depth - Cx; the same for y
};

UCLASS()
class XCXBRIDGEVIEWER_API UXcxViewerSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	FXcxProjection Projection;

	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
};
