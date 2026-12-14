#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

class FMaterialOptimizationAdvisorModule : public IModuleInterface
{
public:
    virtual void StartupModule() override;
    virtual void ShutdownModule() override;

private:
    void RegisterMenus();
    void OpenAdvisorTab();
    TSharedRef<class SDockTab> OnSpawnAdvisorTab(const class FSpawnTabArgs& SpawnTabArgs);

    static const FName AdvisorTabName;
};
