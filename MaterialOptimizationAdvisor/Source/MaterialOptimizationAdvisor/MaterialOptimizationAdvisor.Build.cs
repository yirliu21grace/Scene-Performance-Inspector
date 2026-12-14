using UnrealBuildTool;

public class MaterialOptimizationAdvisor : ModuleRules
{
    public MaterialOptimizationAdvisor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        PrivateDependencyModuleNames.AddRange(new string[]
        {
            "Core",
            "CoreUObject",
            "Engine",
            "InputCore",
            "Slate",
            "SlateCore",
            "UnrealEd",
            "LevelEditor",
            "ToolMenus",
            "Projects",
            "MaterialEditor",
            "RHI",
            "RenderCore"
        });
    }
}
