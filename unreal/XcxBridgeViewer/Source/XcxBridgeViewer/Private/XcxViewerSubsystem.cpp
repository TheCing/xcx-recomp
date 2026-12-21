#include "XcxViewerSubsystem.h"

#include "Engine/World.h"
#include "Misc/CommandLine.h"
#include "XcxViewerActor.h"

bool UXcxViewerSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UXcxViewerSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	if (FParse::Param(FCommandLine::Get(), TEXT("XcxViewerOff"))) return;
	FActorSpawnParameters P;
	P.Name = TEXT("XcxViewer");
	InWorld.SpawnActor<AXcxViewerActor>(AXcxViewerActor::StaticClass(), FTransform::Identity, P);
}
