// The XCX bridge viewer (docs/xcx-unreal-bridge.md, "The viewer").
using UnrealBuildTool;

public class XcxBridgeViewer : ModuleRules
{
	public XcxBridgeViewer(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "ImageCore", "Json", "MeshDescription", "StaticMeshDescription", "ProceduralMeshComponent", "RHI", "RenderCore", "Slate", "SlateCore" });
	}
}
