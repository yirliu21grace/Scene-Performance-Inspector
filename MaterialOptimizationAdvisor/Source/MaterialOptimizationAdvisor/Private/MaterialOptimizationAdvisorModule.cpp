#include "MaterialOptimizationAdvisorModule.h"

#include "SMaterialOptimizationAdvisor.h"
#include "ToolMenus.h"
#include "Widgets/Docking/SDockTab.h"

#define LOCTEXT_NAMESPACE "FMaterialOptimizationAdvisorModule"

const FName FMaterialOptimizationAdvisorModule::AdvisorTabName(TEXT("MaterialOptimizationAdvisor"));

void FMaterialOptimizationAdvisorModule::StartupModule()
{
    FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
        AdvisorTabName,
        FOnSpawnTab::CreateRaw(this, &FMaterialOptimizationAdvisorModule::OnSpawnAdvisorTab))
        .SetDisplayName(LOCTEXT("TabTitle", "Material Optimization Advisor"))
        .SetTooltipText(LOCTEXT("TabTooltip", "Open Material Optimization Advisor."))
        .SetMenuType(ETabSpawnerMenuType::Hidden);

    UToolMenus::RegisterStartupCallback(
        FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FMaterialOptimizationAdvisorModule::RegisterMenus));
}

void FMaterialOptimizationAdvisorModule::ShutdownModule()
{
    UToolMenus::UnRegisterStartupCallback(this);
    UToolMenus::UnregisterOwner(this);
    FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(AdvisorTabName);
}

void FMaterialOptimizationAdvisorModule::RegisterMenus()
{
    FToolMenuOwnerScoped OwnerScoped(this);
    UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
    FToolMenuSection& Section = ToolsMenu->FindOrAddSection(TEXT("MaterialOptimizationAdvisor"));

    Section.AddMenuEntry(
        TEXT("OpenMaterialOptimizationAdvisor"),
        LOCTEXT("MenuLabel", "Material Optimization Advisor"),
        LOCTEXT("MenuTooltip", "Open Material Optimization Advisor."),
        FSlateIcon(),
        FUIAction(FExecuteAction::CreateRaw(this, &FMaterialOptimizationAdvisorModule::OpenAdvisorTab)));
}

void FMaterialOptimizationAdvisorModule::OpenAdvisorTab()
{
    FGlobalTabmanager::Get()->TryInvokeTab(AdvisorTabName);
}

TSharedRef<SDockTab> FMaterialOptimizationAdvisorModule::OnSpawnAdvisorTab(const FSpawnTabArgs& SpawnTabArgs)
{
    return SNew(SDockTab)
        .TabRole(ETabRole::NomadTab)
        [
            SNew(SMaterialOptimizationAdvisor)
        ];
}

IMPLEMENT_MODULE(FMaterialOptimizationAdvisorModule, MaterialOptimizationAdvisor)

#undef LOCTEXT_NAMESPACE
