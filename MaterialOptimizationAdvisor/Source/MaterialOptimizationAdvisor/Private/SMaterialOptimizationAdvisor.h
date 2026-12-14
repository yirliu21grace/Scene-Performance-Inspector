#pragma once

#include "CoreMinimal.h"
#include "MaterialOptimizationAnalyzer.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Input/SComboBox.h"

class STextBlock;
class SVerticalBox;
class SBox;
class SWindow;
class UMeshComponent;
class UStaticMeshComponent;

class SMaterialOptimizationAdvisor : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SMaterialOptimizationAdvisor) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    virtual ~SMaterialOptimizationAdvisor() override;

private:
    enum class EAnalysisScope : uint8
    {
        Selection,
        Level
    };

    enum class ESortColumn : uint8
    {
        Priority,
        Material,
        SceneCost,
        Samples,
        Memory,
        Issue,
        Actors
    };

    enum class EResultColumn : uint8
    {
        Priority,
        Material,
        Importance,
        SceneCost,
        Samples,
        Memory,
        Issue,
        Actors
    };

    enum class ESceneMeasurePhase : uint8
    {
        None,
        BaselineWarmup,
        BaselineSample,
        BaselineMaterialWarmup,
        BaselineMaterialSample
    };

    struct FMeasuredMaterialSlotState
    {
        TWeakObjectPtr<UMeshComponent> Component;
        int32 MaterialIndex = INDEX_NONE;
        bool bHadOverride = false;
        TWeakObjectPtr<UMaterialInterface> OriginalMaterial;
    };

    FReply AnalyzeSelection();
    FReply AnalyzeLevel();
    FReply StopAnalyze();
    FReply ApplyArtistContextToSelection();
    FReply ToggleProjectStandards();
    FReply SaveProjectStandards();
    FReply ResetProjectStandards();
    FReply ToggleIssueExpanded(int32 IssueIndex);
    FReply ActivateIssueRow(int32 IssueIndex);
    FReply FocusIssueInViewport(int32 IssueIndex);
    FReply OpenIssueMaterial(int32 IssueIndex);
    FReply OpenIssueParentMaterial(int32 IssueIndex);
    FReply SortByColumn(ESortColumn Column);

    void RunAnalysis(EAnalysisScope Scope);
    TArray<AActor*> GatherSelectedActors() const;
    TArray<AActor*> GatherLevelActors() const;
    bool CaptureVisibleViewportMeshComponents();

    void RefreshResults();
    void RebuildIssueRows();
    void RecalculateHighPriorityCount();
    TArray<int32> GetFilteredSortedIssueIndices() const;
    bool PassesFilter(const FMOAIssue& Issue) const;

    void LoadStandards();
    void WriteStandards();

    TSharedRef<SWidget> MakeStringWidget(TSharedPtr<FString> Item) const;
    void OnImportanceChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo);
    void OnExposureChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo);
    void OnPriorityFilterChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo);
    void OnSearchChanged(const FText& NewText);

    EMOAImportance SelectedImportanceEnum() const;
    EMOAExposure SelectedExposureEnum() const;
    FText GetSortHeaderText(const FString& Base, ESortColumn Column) const;
    float GetResultColumnWidth(EResultColumn Column) const;
    float GetResultsTableWidth() const;
    float GetMinResultsTableWidth() const;
    float GetMaxResultsTableWidth() const;
    TSharedPtr<SWindow> GetStandaloneHostWindow() const;
    void ResizeHostWindowForStandards(bool bOpening);

    // Scene GPU impact measurement (whole usage group A/B delta).
    void StartAutomaticSceneCostMeasurements();
    bool StartNextAutomaticSceneCostMeasurement();
    bool BeginSceneCostMeasurement(int32 IssueIndex);
    EActiveTimerReturnType TickSceneCostMeasurement(double InCurrentTime, float InDeltaTime);
    void ApplyBaselineMaterialToMeasuredSlots();
    void RestoreMeasuredMaterialSlots();
    void FinishSceneCostMeasurement();
    float CurrentGpuFrameMs() const;
    float GetTargetResolutionScale() const;
    static float Median(TArray<float> Values);
    FString SceneCostText(const FMOAIssue& Issue) const;

    TArray<TSharedPtr<FString>> ImportanceOptions;
    TSharedPtr<FString> SelectedImportance;
    TArray<TSharedPtr<FString>> ExposureOptions;
    TSharedPtr<FString> SelectedExposure;
    TArray<TSharedPtr<FString>> PriorityFilterOptions;
    TSharedPtr<FString> SelectedPriorityFilter;

    FString SearchQuery;
    FMOAProjectStandards Standards;
    FMOAAnalysisResult CurrentResult;
    bool bHasResult = false;
    bool bProjectStandardsVisible = false;
    EAnalysisScope LastAnalysisScope = EAnalysisScope::Level;

    ESortColumn SortColumn = ESortColumn::Priority;
    bool bSortAscending = false;
    TSet<int32> ExpandedIssueIndices;

    // Snapshot of components actually visible in the active level viewport at scan time.
    // Kept until the GPU measurement queue completes to avoid measuring hidden siblings.
    TSet<const UStaticMeshComponent*> VisibleViewportMeshComponents;
    TMap<const UStaticMeshComponent*, TSet<int32>> VisibleViewportMaterialSlots;
    FString VisibilityStatus;
    TMap<const UStaticMeshComponent*, TMap<int32, FString>> VisibilityEvidence;

    // Measurement state.
    bool bSceneMeasurementActive = false;
    int32 MeasuringIssueIndex = INDEX_NONE;
    ESceneMeasurePhase SceneMeasurePhase = ESceneMeasurePhase::None;
    int32 SceneMeasureFrameCounter = 0;
    TArray<float> BaselineGpuSamples;
    TArray<float> BaselineMaterialGpuSamples;
    TArray<FMeasuredMaterialSlotState> MeasuredMaterialSlots;
    TArray<int32> AutoSceneMeasureQueue;
    int32 AutoSceneMeasureQueuePosition = 0;
    bool bAutoSceneMeasurementRunning = false;

    TSharedPtr<SBox> LeftPanelBox;
    TSharedPtr<STextBlock> StatsText;
    TSharedPtr<STextBlock> ShowingText;
    TSharedPtr<SVerticalBox> IssuesBox;
};
