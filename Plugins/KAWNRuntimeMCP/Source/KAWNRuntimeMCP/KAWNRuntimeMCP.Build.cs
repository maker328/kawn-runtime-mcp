// Copyright 2026 KAWN. Licensed under the Apache License, Version 2.0.

using UnrealBuildTool;

public class KAWNRuntimeMCP : ModuleRules
{
	public KAWNRuntimeMCP(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Strictly Runtime-only modules. Zero Editor, UnrealEd, or ToolsetRegistry dependencies.
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"HTTPServer",
			"Json",
			"JsonUtilities",
			"Projects",
			"RenderCore",
			"RHI",
			"ImageWrapper",
			"DeveloperSettings"
		});
	}
}
