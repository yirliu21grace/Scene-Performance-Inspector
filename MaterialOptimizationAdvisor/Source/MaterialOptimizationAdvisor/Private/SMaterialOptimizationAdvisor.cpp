#include "SMaterialOptimizationAdvisor.h"

#include "Editor.h"
#include "EngineGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformTime.h"
#include "Components/MeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Editor/EditorEngine.h"
#include "Engine/Selection.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "UnrealClient.h"
#include "SceneView.h"
#include "ScopedTransaction.h"
#include "GameFramework/Actor.h"
#include "LevelEditorViewport.h"
#include "Framework/Application/SlateApplication.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "Misc/ConfigCacheIni.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SMaterialOptimizationAdvisor"

namespace
{
    const TCHAR* ConfigSection = TEXT("MaterialOptimizationAdvisor.ProjectStandards");

    constexpr float WExpand = 34.0f;
    constexpr float ResultCellPadX = 10.0f;

    struct FColumnWidthRange
    {
        float Min;
        float Max;
    };

    // User-tuned result-table geometry. Header and row cells always use these
    // shared values so every column starts at the same x-coordinate.
    constexpr FColumnWidthRange WPriority  { 76.0f,  92.0f };
    constexpr FColumnWidthRange WMaterial  { 150.0f, 190.0f };
    constexpr FColumnWidthRange WImportance{ 96.0f,  96.0f };
    constexpr FColumnWidthRange WSceneCost { 122.0f, 122.0f };
    constexpr FColumnWidthRange WSamples   { 76.0f,  76.0f };
    constexpr FColumnWidthRange WMemory    { 130.0f, 130.0f };
    constexpr FColumnWidthRange WIssue     { 220.0f, 300.0f };
    constexpr FColumnWidthRange WActors    { 64.0f,  64.0f };

    constexpr float StandardsDrawerWidth = 340.0f;
    constexpr float StandardsDrawerGap = 10.0f;
    constexpr float StandardsWindowDelta = StandardsDrawerWidth + StandardsDrawerGap;

    FSlateColor PriorityColor(int32 PriorityScore)
    {
        if (PriorityScore <= 0) return FSlateColor::UseSubduedForeground();
        if (PriorityScore >= 190) return FSlateColor(FLinearColor(0.95f, 0.30f, 0.24f));
        if (PriorityScore >= 125) return FSlateColor(FLinearColor(0.95f, 0.70f, 0.18f));
        return FSlateColor(FLinearColor(0.35f, 0.72f, 0.95f));
    }

    FString PriorityLabel(int32 PriorityScore)
    {
        if (PriorityScore <= 0) return TEXT("—");
        if (PriorityScore >= 190) return TEXT("HIGH");
        if (PriorityScore >= 125) return TEXT("MEDIUM");
        return TEXT("LOW");
    }

    FString FormatBytes(int64 Bytes)
    {
        const double MB = static_cast<double>(Bytes) / (1024.0 * 1024.0);
        if (MB >= 1024.0)
        {
            return FString::Printf(TEXT("%.2f GB"), MB / 1024.0);
        }
        return FString::Printf(TEXT("%.1f MB"), MB);
    }

    TSharedRef<STextBlock> CellText(const FString& Value, bool bWrap = false)
    {
        return SNew(STextBlock)
            .Text(FText::FromString(Value))
            .ToolTipText(FText::FromString(Value))
            .AutoWrapText(bWrap);
    }

    TSharedRef<STextBlock> CompactCellText(const FString& Value)
    {
        return SNew(STextBlock)
            .Text(FText::FromString(Value))
            .ToolTipText(FText::FromString(Value))
            .AutoWrapText(false)
            .OverflowPolicy(ETextOverflowPolicy::Ellipsis);
    }

    void RemoveTagsWithPrefix(AActor* Actor, const FString& Prefix)
    {
        if (!Actor) return;
        Actor->Tags.RemoveAll([&Prefix](const FName& Tag)
        {
            return Tag.ToString().StartsWith(Prefix);
        });
    }
}

void SMaterialOptimizationAdvisor::Construct(const FArguments& InArgs)
{
    LoadStandards();

    ImportanceOptions = {
        MakeShared<FString>(TEXT("Hero")),
        MakeShared<FString>(TEXT("Focal")),
        MakeShared<FString>(TEXT("Standard")),
        MakeShared<FString>(TEXT("Background"))
    };
    SelectedImportance = ImportanceOptions[2];

    ExposureOptions = {
        MakeShared<FString>(TEXT("Frequent")),
        MakeShared<FString>(TEXT("Normal")),
        MakeShared<FString>(TEXT("Rare"))
    };
    SelectedExposure = ExposureOptions[1];

    PriorityFilterOptions = {
        MakeShared<FString>(TEXT("All priorities")),
        MakeShared<FString>(TEXT("High")),
        MakeShared<FString>(TEXT("Medium")),
        MakeShared<FString>(TEXT("Low"))
    };
    SelectedPriorityFilter = PriorityFilterOptions[0];

    ChildSlot
    [
        SNew(SBorder)
        .Padding(10.0f)
        .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
        [
            SNew(SHorizontalBox)

            // LEFT: analysis controls and results. This side stays unchanged when standards are hidden.
            + SHorizontalBox::Slot()
            .FillWidth(1.0f)
            [
                SAssignNew(LeftPanelBox, SBox)
                [
                SNew(SVerticalBox)

                + SVerticalBox::Slot()
                .AutoHeight()
                .Padding(0.0f, 0.0f, 0.0f, 8.0f)
                [
                    SNew(STextBlock)
                    .Text(LOCTEXT("Title", "Material Optimization Advisor"))
                    .Font(FAppStyle::GetFontStyle("HeadingExtraSmall"))
                ]

                + SVerticalBox::Slot()
                .AutoHeight()
                .Padding(0.0f, 0.0f, 0.0f, 6.0f)
                [
                    SNew(SHorizontalBox)

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 5.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("AnalyzeSelection", "Analyze Selection"))
                        .IsEnabled_Lambda([this](){ return !bSceneMeasurementActive; })
                        .OnClicked(this, &SMaterialOptimizationAdvisor::AnalyzeSelection)
                    ]

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 5.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("AnalyzeLevel", "Analyze Level"))
                        .IsEnabled_Lambda([this](){ return !bSceneMeasurementActive; })
                        .OnClicked(this, &SMaterialOptimizationAdvisor::AnalyzeLevel)
                    ]

                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("StopAnalyze", "Stop Analyze"))
                        .IsEnabled_Lambda([this](){ return bSceneMeasurementActive || bAutoSceneMeasurementRunning; })
                        .OnClicked(this, &SMaterialOptimizationAdvisor::StopAnalyze)
                    ]
                ]

                + SVerticalBox::Slot()
                .AutoHeight()
                .Padding(0.0f, 0.0f, 0.0f, 8.0f)
                [
                    SNew(SHorizontalBox)

                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 5.0f, 0.0f)
                    [
                        SNew(STextBlock).Text(LOCTEXT("ImportanceLabel", "Importance"))
                    ]

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 8.0f, 0.0f)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .OptionsSource(&ImportanceOptions)
                        .OnGenerateWidget(this, &SMaterialOptimizationAdvisor::MakeStringWidget)
                        .OnSelectionChanged(this, &SMaterialOptimizationAdvisor::OnImportanceChanged)
                        .InitiallySelectedItem(SelectedImportance)
                        [
                            SNew(STextBlock).Text_Lambda([this]()
                            {
                                return FText::FromString(SelectedImportance.IsValid() ? *SelectedImportance : TEXT("Standard"));
                            })
                        ]
                    ]

                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 5.0f, 0.0f)
                    [
                        SNew(STextBlock).Text(LOCTEXT("ExposureLabel", "Exposure"))
                    ]

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 8.0f, 0.0f)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .OptionsSource(&ExposureOptions)
                        .OnGenerateWidget(this, &SMaterialOptimizationAdvisor::MakeStringWidget)
                        .OnSelectionChanged(this, &SMaterialOptimizationAdvisor::OnExposureChanged)
                        .InitiallySelectedItem(SelectedExposure)
                        [
                            SNew(STextBlock).Text_Lambda([this]()
                            {
                                return FText::FromString(SelectedExposure.IsValid() ? *SelectedExposure : TEXT("Normal"));
                            })
                        ]
                    ]

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 12.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("ApplyContext", "Apply to Selection"))
                        .OnClicked(this, &SMaterialOptimizationAdvisor::ApplyArtistContextToSelection)
                    ]

                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("ProjectStandards", "Project Standards"))
                        .OnClicked(this, &SMaterialOptimizationAdvisor::ToggleProjectStandards)
                    ]
                ]

                + SVerticalBox::Slot()
                .AutoHeight()
                .Padding(0.0f, 0.0f, 0.0f, 7.0f)
                [
                    SAssignNew(StatsText, STextBlock)
                    .AutoWrapText(true)
                    .Text(FText::GetEmpty())
                    .ColorAndOpacity(FSlateColor::UseSubduedForeground())
                ]

                + SVerticalBox::Slot()
                .AutoHeight()
                .Padding(0.0f, 0.0f, 0.0f, 6.0f)
                [
                    SNew(SHorizontalBox)

                    + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)
                    [
                        SNew(SSearchBox).OnTextChanged(this, &SMaterialOptimizationAdvisor::OnSearchChanged)
                    ]

                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 8.0f, 0.0f)
                    [
                        SNew(SComboBox<TSharedPtr<FString>>)
                        .OptionsSource(&PriorityFilterOptions)
                        .OnGenerateWidget(this, &SMaterialOptimizationAdvisor::MakeStringWidget)
                        .OnSelectionChanged(this, &SMaterialOptimizationAdvisor::OnPriorityFilterChanged)
                        .InitiallySelectedItem(SelectedPriorityFilter)
                        [
                            SNew(STextBlock).Text_Lambda([this]()
                            {
                                return FText::FromString(SelectedPriorityFilter.IsValid() ? *SelectedPriorityFilter : TEXT("All priorities"));
                            })
                        ]
                    ]

                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                    [
                        SAssignNew(ShowingText, STextBlock).Text(FText::GetEmpty()).ColorAndOpacity(FSlateColor::UseSubduedForeground())
                    ]
                ]

                + SVerticalBox::Slot()
                .FillHeight(1.0f)
                [
                    SNew(SScrollBox)
                    .Orientation(Orient_Horizontal)
                    + SScrollBox::Slot()
                    [
                        SNew(SBox)
                        .WidthOverride(TAttribute<FOptionalSize>::CreateLambda([this]()
                        {
                            return FOptionalSize(GetResultsTableWidth());
                        }))
                        [
                            SNew(SVerticalBox)

                            + SVerticalBox::Slot()
                            .AutoHeight()
                            [
                                SNew(SBorder)
                                .Padding(0.0f)
                                .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                                [
                                    SNew(SHorizontalBox)
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(WExpand)]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Priority))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Priority); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("PriorityHeader", "Priority"))]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Material))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Material); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text_Lambda([this](){ return GetSortHeaderText(TEXT("Material"), ESortColumn::Material); })]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Importance))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("ImportanceHeader", "Importance"))]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::SceneCost))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::SceneCost); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("SceneCostHeader", "Scene Cost"))]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Samples))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Samples); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text_Lambda([this](){ return GetSortHeaderText(TEXT("Samples"), ESortColumn::Samples); })]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Memory))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Memory); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text_Lambda([this](){ return GetSortHeaderText(TEXT("Ref. Memory"), ESortColumn::Memory); })]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Issue))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Issue); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text_Lambda([this](){ return GetSortHeaderText(TEXT("Issue"), ESortColumn::Issue); })]]]]]
                                    + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Actors))[SNew(SOverlay) + SOverlay::Slot()[SNew(SButton).ContentPadding(FMargin(0.0f)).OnClicked_Lambda([this](){ return SortByColumn(ESortColumn::Actors); })] + SOverlay::Slot()[SNew(SBox).Visibility(EVisibility::HitTestInvisible)[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text_Lambda([this](){ return GetSortHeaderText(TEXT("Actors"), ESortColumn::Actors); })]]]]]
                                ]
                            ]

                            + SVerticalBox::Slot()
                            .FillHeight(1.0f)
                            [
                                SNew(SScrollBox)
                                + SScrollBox::Slot()
                                [
                                    SAssignNew(IssuesBox, SVerticalBox)
                                ]
                            ]
                        ]
                    ]
                ]
                ]
            ]

            // RIGHT: separate project-standards drawer.
            + SHorizontalBox::Slot()
            .AutoWidth()
            .VAlign(VAlign_Top)
            .Padding(10.0f, 0.0f, 0.0f, 0.0f)
            [
                SNew(SBox)
                .WidthOverride(StandardsDrawerWidth)
                .Visibility_Lambda([this]()
                {
                    return bProjectStandardsVisible ? EVisibility::Visible : EVisibility::Collapsed;
                })
                [
                    SNew(SBorder)
                    .Padding(10.0f)
                    .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                    [
                        SNew(SVerticalBox)

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 8.0f)
                        [
                            SNew(STextBlock)
                            .Text(LOCTEXT("StandardsHeader", "Project Standards"))
                            .Font(FAppStyle::GetFontStyle("NormalFontBold"))
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                        [
                            SNew(STextBlock).Text(LOCTEXT("TargetProfileHeader", "TARGET CONDITIONS")).ColorAndOpacity(FSlateColor::UseSubduedForeground())
                        ]


                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(132.0f)[SNew(STextBlock).Text(LOCTEXT("ResolutionLabel", "Target Resolution"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(72.0f)[SNew(SSpinBox<int32>).MinValue(320).MaxValue(16384).Value_Lambda([this](){ return Standards.TargetResolutionX; }).OnValueChanged_Lambda([this](int32 V){ Standards.TargetResolutionX = V; })]]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.0f, 0.0f)[SNew(STextBlock).Text(FText::FromString(TEXT("x")))]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(72.0f)[SNew(SSpinBox<int32>).MinValue(240).MaxValue(16384).Value_Lambda([this](){ return Standards.TargetResolutionY; }).OnValueChanged_Lambda([this](int32 V){ Standards.TargetResolutionY = V; })]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 7.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(132.0f)[SNew(STextBlock).Text(LOCTEXT("FPSLabel", "Target FPS"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(72.0f)[SNew(SSpinBox<int32>).MinValue(15).MaxValue(360).Value_Lambda([this](){ return Standards.TargetFPS; }).OnValueChanged_Lambda([this](int32 V){ Standards.TargetFPS = V; })]]
                            + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(8.0f, 0.0f, 0.0f, 0.0f)[SNew(STextBlock).Text_Lambda([this](){ const float Budget = Standards.TargetFPS > 0 ? 1000.0f / static_cast<float>(Standards.TargetFPS) : 0.0f; return FText::FromString(FString::Printf(TEXT("%.2f ms frame"), Budget)); }).ColorAndOpacity(FSlateColor::UseSubduedForeground())]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f, 0.0f, 6.0f)[SNew(SSeparator)]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(STextBlock).Text(LOCTEXT("PerformanceBudgetHeader", "PERFORMANCE BUDGET")).ColorAndOpacity(FSlateColor::UseSubduedForeground())
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(156.0f)]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)[SNew(SBox).WidthOverride(66.0f).HAlign(HAlign_Center)[SNew(STextBlock).Text(LOCTEXT("WarnHeader", "WARN")).ColorAndOpacity(FSlateColor::UseSubduedForeground())]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(66.0f).HAlign(HAlign_Center)[SNew(STextBlock).Text(LOCTEXT("HighHeader", "HIGH")).ColorAndOpacity(FSlateColor::UseSubduedForeground())]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(24.0f)]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("SceneGpuLabel", "Scene Cost"))]]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)[SNew(SBox).WidthOverride(66.0f)[SNew(SSpinBox<float>).MinValue(0.01f).MaxValue(20.0f).Delta(0.05f).MinFractionalDigits(2).MaxFractionalDigits(2).Value_Lambda([this](){ return Standards.SceneGpuCostWarningMs; }).OnValueChanged_Lambda([this](float V){ Standards.SceneGpuCostWarningMs = V; })]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(66.0f)[SNew(SSpinBox<float>).MinValue(0.01f).MaxValue(30.0f).Delta(0.05f).MinFractionalDigits(2).MaxFractionalDigits(2).Value_Lambda([this](){ return Standards.SceneGpuCostHighMs; }).OnValueChanged_Lambda([this](float V){ Standards.SceneGpuCostHighMs = V; })]]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.0f, 0.0f, 0.0f, 0.0f)[SNew(SBox).WidthOverride(24.0f)[SNew(STextBlock).Text(FText::FromString(TEXT("ms")))]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("MemoryLabel", "Active Texture Memory"))]]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)[SNew(SBox).WidthOverride(66.0f)[SNew(SSpinBox<int32>).MinValue(1).MaxValue(4096).Value_Lambda([this](){ return Standards.TextureMemoryWarningMB; }).OnValueChanged_Lambda([this](int32 V){ Standards.TextureMemoryWarningMB = V; })]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(66.0f)[SNew(SSpinBox<int32>).MinValue(1).MaxValue(8192).Value_Lambda([this](){ return Standards.TextureMemoryHighMB; }).OnValueChanged_Lambda([this](int32 V){ Standards.TextureMemoryHighMB = V; })]]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.0f, 0.0f, 0.0f, 0.0f)[SNew(SBox).WidthOverride(24.0f)[SNew(STextBlock).Text(LOCTEXT("MemoryUnit", "MB"))]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                        [
                            SNew(STextBlock).Text(LOCTEXT("BudgetDisplayOnly", "Scene Cost: reference only. Memory uses current compiled texture bindings and effective mip settings; shared resources are not exclusive VRAM."))
                            .AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f, 0.0f, 6.0f)[SNew(SSeparator)]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                        [
                            SNew(STextBlock).Text(LOCTEXT("GuidelinesHeader", "COMPLEXITY GUIDELINES")).ColorAndOpacity(FSlateColor::UseSubduedForeground())
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("SamplesLabel", "Texture Samples"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(138.0f)[SNew(SSpinBox<int32>).MinValue(1).MaxValue(128).Value_Lambda([this](){ return Standards.PixelTextureSamplesGuideline; }).OnValueChanged_Lambda([this](int32 V){ Standards.PixelTextureSamplesGuideline = V; })]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("SlotsLabel", "Material Slots"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(138.0f)[SNew(SSpinBox<int32>).MinValue(1).MaxValue(64).Value_Lambda([this](){ return Standards.MaterialSlotsGuideline; }).OnValueChanged_Lambda([this](int32 V){ Standards.MaterialSlotsGuideline = V; })]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("ExpressionsLabel", "Material Expressions"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(138.0f)[SNew(SSpinBox<int32>).MinValue(1).MaxValue(4000).Value_Lambda([this](){ return Standards.MaterialExpressionsGuideline; }).OnValueChanged_Lambda([this](int32 V){ Standards.MaterialExpressionsGuideline = V; })]]
                        ]

                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 8.0f)
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(156.0f)[SNew(STextBlock).Text(LOCTEXT("MaxTextureLabel", "Max Texture Size"))]]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(138.0f)[SNew(SSpinBox<int32>).MinValue(256).MaxValue(16384).Delta(256).Value_Lambda([this](){ return Standards.MaxTextureDimension; }).OnValueChanged_Lambda([this](int32 V){ Standards.MaxTextureDimension = V; })]]
                            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.0f, 0.0f, 0.0f, 0.0f)[SNew(SBox).WidthOverride(24.0f)[SNew(STextBlock).Text(LOCTEXT("TextureUnit", "px"))]]
                        ]

                        + SVerticalBox::Slot().AutoHeight()
                        [
                            SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1.0f)[SNew(SBox)]
                            + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 5.0f, 0.0f)[SNew(SButton).Text(LOCTEXT("SaveStandards", "Save")).OnClicked(this, &SMaterialOptimizationAdvisor::SaveProjectStandards)]
                            + SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("ResetStandards", "Reset")).OnClicked(this, &SMaterialOptimizationAdvisor::ResetProjectStandards)]
                        ]
                    ]
                ]
            ]
        ]
    ];
}

SMaterialOptimizationAdvisor::~SMaterialOptimizationAdvisor()
{
    if (bSceneMeasurementActive)
    {
        RestoreMeasuredMaterialSlots();
    }
}

float SMaterialOptimizationAdvisor::GetMinResultsTableWidth() const
{
    return WExpand
        + WPriority.Min + WMaterial.Min + WImportance.Min
        + WSceneCost.Min + WSamples.Min + WMemory.Min
        + WIssue.Min + WActors.Min;
}

float SMaterialOptimizationAdvisor::GetMaxResultsTableWidth() const
{
    return WExpand
        + WPriority.Max + WMaterial.Max + WImportance.Max
        + WSceneCost.Max + WSamples.Max + WMemory.Max
        + WIssue.Max + WActors.Max;
}

float SMaterialOptimizationAdvisor::GetResultsTableWidth() const
{
    // Keep one stable table geometry. Smaller windows scroll horizontally instead
    // of recalculating each column independently during Slate layout passes.
    return GetMaxResultsTableWidth();
}

float SMaterialOptimizationAdvisor::GetResultColumnWidth(EResultColumn Column) const
{
    switch (Column)
    {
    case EResultColumn::Material: return WMaterial.Max;
    case EResultColumn::Importance: return WImportance.Max;
    case EResultColumn::SceneCost: return WSceneCost.Max;
    case EResultColumn::Samples: return WSamples.Max;
    case EResultColumn::Memory: return WMemory.Max;
    case EResultColumn::Issue: return WIssue.Max;
    case EResultColumn::Actors: return WActors.Max;
    case EResultColumn::Priority:
    default: return WPriority.Max;
    }
}

TSharedPtr<SWindow> SMaterialOptimizationAdvisor::GetStandaloneHostWindow() const
{
    if (!FSlateApplication::IsInitialized())
    {
        return nullptr;
    }

    TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(AsShared());
    if (!Window.IsValid())
    {
        return nullptr;
    }

    // Never resize the main Unreal Editor window when this tab is docked.
    const FString WindowTitle = Window->GetTitle().ToString();
    if (!WindowTitle.Contains(TEXT("Material Optimization Advisor"), ESearchCase::IgnoreCase))
    {
        return nullptr;
    }
    return Window;
}

void SMaterialOptimizationAdvisor::ResizeHostWindowForStandards(bool bOpening)
{
    TSharedPtr<SWindow> Window = GetStandaloneHostWindow();
    if (!Window.IsValid() || Window->IsWindowMaximized())
    {
        return;
    }

    // Widget dimensions are Slate units while ReshapeWindow uses screen-space size.
    // Account for the window DPI so opening the drawer adds its true rendered width
    // instead of stealing width from the results panel on scaled displays.
    const float DPIScale = FMath::Max(Window->GetDPIScaleFactor(), 0.01f);
    const float DrawerScreenWidth = StandardsWindowDelta * DPIScale;

    const FVector2D CurrentSize = Window->GetSizeInScreen();
    const FVector2D CurrentPosition = Window->GetPositionInScreen();
    const float DesiredWidth = FMath::Max(320.0f, CurrentSize.X + (bOpening ? DrawerScreenWidth : -DrawerScreenWidth));

    Window->ReshapeWindow(CurrentPosition, FVector2D(DesiredWidth, CurrentSize.Y));
}

FReply SMaterialOptimizationAdvisor::AnalyzeSelection()
{
    RunAnalysis(EAnalysisScope::Selection);
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::AnalyzeLevel()
{
    RunAnalysis(EAnalysisScope::Level);
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::StopAnalyze()
{
    AutoSceneMeasureQueue.Reset();
    AutoSceneMeasureQueuePosition = 0;
    bAutoSceneMeasurementRunning = false;

    if (bSceneMeasurementActive)
    {
        RestoreMeasuredMaterialSlots();
    }

    bSceneMeasurementActive = false;
    SceneMeasurePhase = ESceneMeasurePhase::None;
    MeasuringIssueIndex = INDEX_NONE;
    BaselineGpuSamples.Reset();
    BaselineMaterialGpuSamples.Reset();

    if (bHasResult)
    {
        RefreshResults();
    }

    return FReply::Handled();
}

void SMaterialOptimizationAdvisor::RunAnalysis(EAnalysisScope Scope)
{
    if (bSceneMeasurementActive)
    {
        RestoreMeasuredMaterialSlots();
        bSceneMeasurementActive = false;
        SceneMeasurePhase = ESceneMeasurePhase::None;
        MeasuringIssueIndex = INDEX_NONE;
    }
    AutoSceneMeasureQueue.Reset();
    AutoSceneMeasureQueuePosition = 0;
    bAutoSceneMeasurementRunning = false;

    LastAnalysisScope = Scope;
    Standards.SceneGpuCostHighMs = FMath::Max(Standards.SceneGpuCostHighMs, Standards.SceneGpuCostWarningMs);
    Standards.TextureMemoryHighMB = FMath::Max(Standards.TextureMemoryHighMB, Standards.TextureMemoryWarningMB);
    Standards.TargetFPS = FMath::Max(Standards.TargetFPS, 1);

    const bool bViewportReady = CaptureVisibleViewportMeshComponents();
    TArray<AActor*> Actors;
    if (bViewportReady && VisibleViewportMeshComponents.Num() > 0)
    {
        Actors = Scope == EAnalysisScope::Selection ? GatherSelectedActors() : GatherLevelActors();
    }
    // Fail closed: if the viewport cannot be queried, never fall back to scanning
    // offscreen / occluded meshes. An empty viewport returns an empty analysis.
    CurrentResult = FMaterialOptimizationAnalyzer::AnalyzeActors(
        Actors, Standards, &VisibleViewportMeshComponents, &VisibleViewportMaterialSlots);
    for (FMOAIssue& Issue : CurrentResult.Issues)
    {
        TArray<FString> EvidenceLines;
        for (const TWeakObjectPtr<AActor>& WeakActor : Issue.RelatedActors)
        {
            if (AActor* Actor = WeakActor.Get())
            {
                TArray<UStaticMeshComponent*> Components;
                Actor->GetComponents<UStaticMeshComponent>(Components);
                for (UStaticMeshComponent* Component : Components)
                    if (const TMap<int32, FString>* Slots = VisibilityEvidence.Find(Component))
                        for (const TPair<int32, FString>& Slot : *Slots)
                            if (Component->GetMaterial(Slot.Key) == Issue.MaterialAsset.Get())
                                EvidenceLines.AddUnique(Slot.Value);
            }
        }
        Issue.VisibilityEvidence = FString::Join(EvidenceLines, TEXT("\n"));
    }
    bHasResult = true;
    ExpandedIssueIndices.Reset();
    RefreshResults();
    StartAutomaticSceneCostMeasurements();
}

// Snapshot the editor's visible hit-proxy buffer, not just its camera frustum.
// Picking pixels provide surface evidence, with limitations for some render paths. The active viewport already follows a piloted
// camera; otherwise it uses the ordinary perspective editor camera.
bool SMaterialOptimizationAdvisor::CaptureVisibleViewportMeshComponents()
{
    VisibleViewportMeshComponents.Reset();
    VisibleViewportMaterialSlots.Reset();
    VisibilityEvidence.Reset();
    VisibilityStatus = TEXT("Visibility: no readable perspective viewport; scan skipped.");
    FLevelEditorViewportClient* Client = nullptr;
    if (GEditor)
    {
        // Prefer the active level viewport; never silently choose the first of
        // several unrelated viewports when the current one cannot be identified.
        for (FLevelEditorViewportClient* Candidate : GEditor->GetLevelViewportClients())
            if (Candidate && Candidate->Viewport == GEditor->GetActiveViewport()
                && Candidate->GetViewportType() == LVT_Perspective)
                Client = Candidate;
    }
    if (!Client && GCurrentLevelEditingViewportClient
        && GCurrentLevelEditingViewportClient->Viewport
        && GCurrentLevelEditingViewportClient->GetViewportType() == LVT_Perspective)
        Client = GCurrentLevelEditingViewportClient;

    if (!Client || !Client->Viewport)
    {
        UE_LOG(LogTemp, Warning, TEXT("MOA: No active perspective level viewport; visibility-restricted scan skipped."));
        return false;
    }

    FViewport* Viewport = Client->Viewport;
    const FIntPoint Size = Viewport->GetSizeXY();
    if (Size.X <= 0 || Size.Y <= 0)
    {
        return false;
    }

    FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
        Viewport, Client->GetScene(), Client->EngineShowFlags).SetRealtimeUpdate(Client->IsRealtime()));
    FSceneView* SceneView = Client->CalcSceneView(&ViewFamily);
    if (!SceneView)
    {
        VisibilityStatus = TEXT("Visibility: cannot resolve the active view/camera rectangle; scan skipped.");
        return false;
    }
    // UnscaledViewRect uses viewport pixel coordinates and honors the active
    // view's aspect-ratio constraint, excluding letterbox/pillarbox regions.
    const FIntRect ViewRect = SceneView->UnscaledViewRect;
    const FIntRect ScanRect(
        FMath::Clamp(ViewRect.Min.X, 0, Size.X), FMath::Clamp(ViewRect.Min.Y, 0, Size.Y),
        FMath::Clamp(ViewRect.Max.X, 0, Size.X), FMath::Clamp(ViewRect.Max.Y, 0, Size.Y));
    if (ScanRect.Width() <= 0 || ScanRect.Height() <= 0)
    {
        VisibilityStatus = TEXT("Visibility: active camera rectangle is empty; scan skipped.");
        return false;
    }
    // The editor can render this buffer on demand. Query it once per analysis
    // rather than performing collision rays for every mesh, which would also
    // miss render-only occluders. No expensive hit-proxy refresh in GPU A/B.
    // Rebuild after material A/B restores or camera changes; stale picking data
    // can refer to geometry from a previous viewport state.
    Viewport->InvalidateHitProxy();
    TArray<HHitProxy*> HitProxies;
    Viewport->GetHitProxyMap(FIntRect(0, 0, Size.X, Size.Y), HitProxies);
    if (HitProxies.IsEmpty())
    {
        VisibilityStatus = TEXT("Visibility: viewport returned no picking pixels; scan skipped.");
        UE_LOG(LogTemp, Warning, TEXT("MOA: No hit-proxy pixels returned by current viewport."));
        return false;
    }

    if (static_cast<int64>(HitProxies.Num()) != static_cast<int64>(Size.X) * Size.Y)
    {
        VisibilityStatus = TEXT("Visibility: picking buffer size does not match the viewport; scan skipped instead of using incorrect pixel coordinates.");
        return false;
    }
    int32 OutsideFramePixels = 0;
    TSet<const UStaticMeshComponent*> AmbiguousComponents;
    TSet<HHitProxy*> Processed;
    for (int32 PixelIndex = 0; PixelIndex < HitProxies.Num(); ++PixelIndex)
    {
        const FIntPoint Pixel(PixelIndex % Size.X, PixelIndex / Size.X);
        // Apply the camera rectangle before deduplicating proxies: an asset can
        // have both outside-frame and inside-frame pixels.
        if (!ScanRect.Contains(Pixel))
        {
            if (HitProxies[PixelIndex]) ++OutsideFramePixels;
            continue;
        }
        HHitProxy* Proxy = HitProxies[PixelIndex];
        if (!Proxy || Processed.Contains(Proxy))
        {
            continue;
        }
        Processed.Add(Proxy);

        const UStaticMeshComponent* Mesh = nullptr;
        int32 VisibleMaterialIndex = INDEX_NONE;
        int32 VisibleSectionIndex = INDEX_NONE;
        if (Proxy->IsA(HActor::StaticGetType()))
        {
            const HActor* HitActor = static_cast<const HActor*>(Proxy);
            Mesh = Cast<UStaticMeshComponent>(HitActor->PrimComponent.Get());
            VisibleMaterialIndex = HitActor->MaterialIndex;
            VisibleSectionIndex = HitActor->SectionIndex;
        }
        else if (Proxy->IsA(HInstancedStaticMeshInstance::StaticGetType()))
        {
            Mesh = static_cast<const HInstancedStaticMeshInstance*>(Proxy)->Component.Get();
        }

        if (IsValid(Mesh) && Mesh->IsRegistered() && Mesh->IsVisible()
            && IsValid(Mesh->GetOwner()) && !Mesh->GetOwner()->IsHiddenEd())
        {
            // Actor/instance picking alone does not prove a visible mesh section.
            // Never infer slot zero merely because the component has one slot.
            if (VisibleSectionIndex < 0 || VisibleMaterialIndex < 0 || VisibleMaterialIndex >= Mesh->GetNumMaterials())
            {
                AmbiguousComponents.Add(Mesh);
                UE_LOG(LogTemp, Display, TEXT("MOA_VISIBILITY SKIP actor=%s component=%s reason=no-section-and-slot-evidence section=%d slot=%d"),
                    *Mesh->GetOwner()->GetPathName(), *Mesh->GetPathName(), VisibleSectionIndex, VisibleMaterialIndex);
                continue;
            }
            const FString Evidence = FString::Printf(TEXT("Actor %s | Component %s | Section %d | Slot %d | First picking pixel (%d,%d) in %dx%d. Editor picking evidence only; final-render occlusion not verified."),
                *Mesh->GetOwner()->GetPathName(), *Mesh->GetPathName(), VisibleSectionIndex, VisibleMaterialIndex,
                Pixel.X, Pixel.Y, Size.X, Size.Y);
            VisibilityEvidence.FindOrAdd(Mesh).Add(VisibleMaterialIndex, Evidence);
            UE_LOG(LogTemp, Display, TEXT("MOA_VISIBILITY INCLUDE %s"), *Evidence);
            VisibleViewportMeshComponents.Add(Mesh);
            VisibleViewportMaterialSlots.FindOrAdd(Mesh).Add(VisibleMaterialIndex);
        }
    }

    VisibilityStatus = FString::Printf(TEXT("Scan rectangle: (%d,%d)-(%d,%d) in %dx%d viewport | Outside-frame picking pixels ignored: %d | Unresolved section components skipped: %d. Picking visibility is not final-render depth validation."),
        ScanRect.Min.X, ScanRect.Min.Y, ScanRect.Max.X, ScanRect.Max.Y,
        Size.X, Size.Y, OutsideFramePixels, AmbiguousComponents.Num());
    UE_LOG(LogTemp, Display, TEXT("MOA_VISIBILITY %s"), *VisibilityStatus);
    UE_LOG(LogTemp, Display, TEXT("MOA: Viewport hit-proxy scan selected %d visible mesh components (%dx%d pixels)."),
        VisibleViewportMeshComponents.Num(), Size.X, Size.Y);
    return true;
}

TArray<AActor*> SMaterialOptimizationAdvisor::GatherSelectedActors() const
{
    TArray<AActor*> Actors;
    if (!GEditor) return Actors;

    USelection* Selection = GEditor->GetSelectedActors();
    if (!Selection) return Actors;

    for (FSelectionIterator It(*Selection); It; ++It)
    {
        if (AActor* Actor = Cast<AActor>(*It))
        {
            Actors.Add(Actor);
        }
    }
    return Actors;
}

TArray<AActor*> SMaterialOptimizationAdvisor::GatherLevelActors() const
{
    TArray<AActor*> Actors;
    if (!GEditor) return Actors;
    UWorld* World = GEditor->GetEditorWorldContext().World();
    if (!World) return Actors;

    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (IsValid(Actor) && !Actor->IsTemplate())
        {
            Actors.Add(Actor);
        }
    }
    return Actors;
}

FReply SMaterialOptimizationAdvisor::ApplyArtistContextToSelection()
{
    if (!GEditor) return FReply::Handled();
    USelection* Selection = GEditor->GetSelectedActors();
    if (!Selection) return FReply::Handled();

    if (Selection->Num() == 0)
    {
        if (StatsText.IsValid()) StatsText->SetText(LOCTEXT("NoActorsForContext", "No Actors selected. Select an Actor in the viewport or Outliner, then Apply to Selection."));
        return FReply::Handled();
    }
    const FScopedTransaction Transaction(LOCTEXT("ApplyArtistContextTransaction", "Apply Material Advisor Artist Context"));
    const EMOAImportance Importance = SelectedImportanceEnum();
    const EMOAExposure Exposure = SelectedExposureEnum();
    int32 AppliedActorCount = 0;

    for (FSelectionIterator It(*Selection); It; ++It)
    {
        AActor* Actor = Cast<AActor>(*It);
        if (!Actor) continue;

        Actor->Modify();
        RemoveTagsWithPrefix(Actor, TEXT("MOA_Importance_"));
        RemoveTagsWithPrefix(Actor, TEXT("MOA_Exposure_"));
        Actor->Tags.AddUnique(FName(*FString::Printf(TEXT("MOA_Importance_%s"), *FMaterialOptimizationAnalyzer::ImportanceToString(Importance))));
        Actor->Tags.AddUnique(FName(*FString::Printf(TEXT("MOA_Exposure_%s"), *FMaterialOptimizationAnalyzer::ExposureToString(Exposure))));
        Actor->PostEditChange();
        Actor->MarkPackageDirty();
        ++AppliedActorCount;
        UE_LOG(LogTemp, Display, TEXT("MOA_CONTEXT actor=%s importance=%s exposure=%s"), *Actor->GetPathName(),
            *FMaterialOptimizationAnalyzer::ImportanceToString(Importance), *FMaterialOptimizationAnalyzer::ExposureToString(Exposure));
    }

    if (bHasResult)
    {
        RunAnalysis(LastAnalysisScope);
    }
    if (StatsText.IsValid())
        StatsText->SetText(FText::FromString(FString::Printf(TEXT("Applied %s / %s to %d Actor(s). "),
            *FMaterialOptimizationAnalyzer::ImportanceToString(Importance), *FMaterialOptimizationAnalyzer::ExposureToString(Exposure), AppliedActorCount)
            + StatsText->GetText().ToString()));

    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::ToggleProjectStandards()
{
    const bool bOpening = !bProjectStandardsVisible;
    bProjectStandardsVisible = bOpening;
    ResizeHostWindowForStandards(bOpening);
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::SaveProjectStandards()
{
    WriteStandards();
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::ResetProjectStandards()
{
    Standards = FMOAProjectStandards();
    WriteStandards();
    return FReply::Handled();
}

void SMaterialOptimizationAdvisor::LoadStandards()
{
    if (!GConfig) return;
    GConfig->GetInt(ConfigSection, TEXT("TargetResolutionX"), Standards.TargetResolutionX, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("TargetResolutionY"), Standards.TargetResolutionY, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("TargetFPS"), Standards.TargetFPS, GEditorPerProjectIni);
    GConfig->GetFloat(ConfigSection, TEXT("SceneGpuCostWarningMs"), Standards.SceneGpuCostWarningMs, GEditorPerProjectIni);
    GConfig->GetFloat(ConfigSection, TEXT("SceneGpuCostHighMs"), Standards.SceneGpuCostHighMs, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("TextureMemoryWarningMB"), Standards.TextureMemoryWarningMB, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("TextureMemoryHighMB"), Standards.TextureMemoryHighMB, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("PixelTextureSamplesGuideline"), Standards.PixelTextureSamplesGuideline, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("MaterialSlotsGuideline"), Standards.MaterialSlotsGuideline, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("MaterialExpressionsGuideline"), Standards.MaterialExpressionsGuideline, GEditorPerProjectIni);
    GConfig->GetInt(ConfigSection, TEXT("MaxTextureDimension"), Standards.MaxTextureDimension, GEditorPerProjectIni);
}

void SMaterialOptimizationAdvisor::WriteStandards()
{
    Standards.SceneGpuCostHighMs = FMath::Max(Standards.SceneGpuCostHighMs, Standards.SceneGpuCostWarningMs);
    Standards.TextureMemoryHighMB = FMath::Max(Standards.TextureMemoryHighMB, Standards.TextureMemoryWarningMB);
    Standards.TargetFPS = FMath::Max(Standards.TargetFPS, 1);

    if (!GConfig) return;
    GConfig->SetInt(ConfigSection, TEXT("TargetResolutionX"), Standards.TargetResolutionX, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("TargetResolutionY"), Standards.TargetResolutionY, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("TargetFPS"), Standards.TargetFPS, GEditorPerProjectIni);
    GConfig->SetFloat(ConfigSection, TEXT("SceneGpuCostWarningMs"), Standards.SceneGpuCostWarningMs, GEditorPerProjectIni);
    GConfig->SetFloat(ConfigSection, TEXT("SceneGpuCostHighMs"), Standards.SceneGpuCostHighMs, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("TextureMemoryWarningMB"), Standards.TextureMemoryWarningMB, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("TextureMemoryHighMB"), Standards.TextureMemoryHighMB, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("PixelTextureSamplesGuideline"), Standards.PixelTextureSamplesGuideline, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("MaterialSlotsGuideline"), Standards.MaterialSlotsGuideline, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("MaterialExpressionsGuideline"), Standards.MaterialExpressionsGuideline, GEditorPerProjectIni);
    GConfig->SetInt(ConfigSection, TEXT("MaxTextureDimension"), Standards.MaxTextureDimension, GEditorPerProjectIni);
    GConfig->Flush(false, GEditorPerProjectIni);
}

void SMaterialOptimizationAdvisor::RefreshResults()
{
    if (!bHasResult)
    {
        return;
    }

    RecalculateHighPriorityCount();

    int32 FindingTotal = 0;
    for (const FMOAIssue& Row : CurrentResult.Issues) FindingTotal += Row.FindingCount;
    const FString MemorySummary = FormatBytes(CurrentResult.Metrics.TextureMemoryBytes) + (CurrentResult.Metrics.bTextureMemoryComplete ? TEXT("") : TEXT(" (partial)"));
    StatsText->SetText(FText::FromString(FString::Printf(
        TEXT("Materials %d   |   Layer hints %d   |   Issues %d   |   High Priority %d   |   Textures %d   |   Texture Memory %s"),
        CurrentResult.Metrics.UniqueMaterials,
        CurrentResult.Metrics.LayeredCandidates,
        FindingTotal,
        CurrentResult.Metrics.HighPriorityIssues,
        CurrentResult.Metrics.UniqueTextures,
        *MemorySummary)));

    if (!VisibilityStatus.IsEmpty() && !VisibilityStatus.StartsWith(TEXT("Scan rectangle:")))
        StatsText->SetText(FText::FromString(StatsText->GetText().ToString() + TEXT("\n") + VisibilityStatus));
    RebuildIssueRows();
}

void SMaterialOptimizationAdvisor::RecalculateHighPriorityCount()
{
    CurrentResult.Metrics.HighPriorityIssues = 0;
    for (const FMOAIssue& Issue : CurrentResult.Issues)
    {
        if (Issue.PriorityScore >= 190)
        {
            ++CurrentResult.Metrics.HighPriorityIssues;
        }
    }
}

void SMaterialOptimizationAdvisor::RebuildIssueRows()
{
    if (!IssuesBox.IsValid()) return;
    IssuesBox->ClearChildren();

    const TArray<int32> Indices = GetFilteredSortedIssueIndices();
    if (ShowingText.IsValid())
    {
        ShowingText->SetText(FText::FromString(FString::Printf(TEXT("%d / %d"), Indices.Num(), CurrentResult.Issues.Num())));
    }

    for (int32 IssueIndex : Indices)
    {
        if (!CurrentResult.Issues.IsValidIndex(IssueIndex)) continue;
        const FMOAIssue& Issue = CurrentResult.Issues[IssueIndex];
        const bool bExpanded = ExpandedIssueIndices.Contains(IssueIndex);

        TSharedRef<SHorizontalBox> LocateRow = SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Priority))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text(FText::FromString(PriorityLabel(Issue.PriorityScore))).ToolTipText(FText::FromString(Issue.PriorityEvidence)).ColorAndOpacity(PriorityColor(Issue.PriorityScore))]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Material))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CompactCellText(Issue.MaterialName)]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Importance))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CellText(Issue.Importance)]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::SceneCost))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CellText(SceneCostText(Issue))]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Samples))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CellText(FString::FromInt(Issue.PixelTextureSamples))]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Memory))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CellText(Issue.bUsedTextureDataAvailable ? FormatBytes(Issue.TextureMemoryBytes) : TEXT("Pending / N/A"))]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Issue))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[CompactCellText(Issue.Issue)]]]
            + SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(GetResultColumnWidth(EResultColumn::Actors))[SNew(SHorizontalBox) + SHorizontalBox::Slot().FillWidth(1.0f).Padding(ResultCellPadX, 0.0f).VAlign(VAlign_Center)[SNew(STextBlock).Text(FText::AsNumber(Issue.RelatedActors.Num()))]]];

        TSharedRef<SVerticalBox> RowContent = SNew(SVerticalBox);
        RowContent->AddSlot().AutoHeight()
        [
            SNew(SHorizontalBox)

            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SBox)
                .WidthOverride(WExpand)
                [
                    SNew(SButton)
                    .ContentPadding(FMargin(0.0f))
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    .OnClicked_Lambda([this, IssueIndex](){ return ToggleIssueExpanded(IssueIndex); })
                    [
                        CellText(bExpanded ? TEXT("v") : TEXT(">"))
                    ]
                ]
            ]

            + SHorizontalBox::Slot().FillWidth(1.0f)
            [
                SNew(SOverlay)
                + SOverlay::Slot()
                [
                    SNew(SButton)
                    .ContentPadding(FMargin(0.0f))
                    .HAlign(HAlign_Fill)
                    .VAlign(VAlign_Fill)
                    .ToolTipText(FText::FromString(Issue.MaterialName + TEXT(" | ") + Issue.Issue + TEXT(" | ") + Issue.Metric))
                    .OnClicked_Lambda([this, IssueIndex](){ return ActivateIssueRow(IssueIndex); })
                ]
                + SOverlay::Slot()
                [
                    SNew(SBox)
                    .Visibility(EVisibility::HitTestInvisible)
                    [
                        LocateRow
                    ]
                ]
            ]
        ];

        if (bExpanded)
        {
            RowContent->AddSlot().AutoHeight().Padding(WExpand, 7.0f, 4.0f, 4.0f)
            [
                SNew(SVerticalBox)

                + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(FText::FromString(Issue.bMaterialInstance ? TEXT("Open Material Instance") : TEXT("Open Material")))
                        .OnClicked_Lambda([this, IssueIndex](){ return OpenIssueMaterial(IssueIndex); })
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 0.0f, 6.0f, 0.0f)
                    [
                        SNew(SButton)
                        .Text(LOCTEXT("OpenParentMaterial", "Open Parent Material"))
                        .IsEnabled_Lambda([this, IssueIndex]()
                        {
                            return CurrentResult.Issues.IsValidIndex(IssueIndex)
                                && CurrentResult.Issues[IssueIndex].ParentMaterialAsset.IsValid();
                        })
                        .OnClicked_Lambda([this, IssueIndex](){ return OpenIssueParentMaterial(IssueIndex); })
                    ]
                ]

                + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(FString::Printf(
                        TEXT("Material: %s   |   Parent: %s   |   Blend: %s   |   Two Sided: %s"),
                        *Issue.MaterialName,
                        *Issue.BaseMaterialName,
                        *Issue.BlendMode,
                        Issue.bTwoSided ? TEXT("Yes") : TEXT("No"))))
                    .ColorAndOpacity(FSlateColor::UseSubduedForeground())
                    .AutoWrapText(true)
                ]

                + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                [
                    SNew(SBorder)
                    .Padding(7.0f)
                    .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("PerformanceHeader", "Performance"))]
                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 3.0f, 0.0f, 0.0f)[CellText(Issue.bSceneGpuCostMeasured ? FString::Printf(TEXT("Scene GPU delta reference: %s"), *SceneCostText(Issue)) : TEXT("Measured Scene GPU Delta: measuring automatically after analysis..."), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(Issue.bSceneGpuCostMeasured ? FString::Printf(TEXT("Original GPU median: %.2f ms   |   Baseline GPU median: %.2f ms   |   Samples/state: %d"), Issue.OriginalGpuMedianMs, Issue.BaselineGpuMedianMs, Issue.SceneGpuSampleCount) : TEXT(""), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(TEXT("Reference only | * = low confidence | Baseline: UE Default Surface"), true)]
                    ]
                ]

                + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                [
                    SNew(SBorder)
                    .Padding(7.0f)
                    .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("UsageHeader", "Usage Context"))]
                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 3.0f, 0.0f, 0.0f)[CellText(FString::Printf(TEXT("Rendering: %s   |   Instances: %d   |   Actors: %d   |   Slot uses: %d"), *Issue.UsageType, Issue.InstanceCount, Issue.RelatedActors.Num(), Issue.SlotUses), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("Importance: %s   |   Exposure: %s   |   Closest distance: %.1f m"), *Issue.Importance, *Issue.Exposure, Issue.MinDistanceCm / 100.0), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(Issue.ArtistContextSummary, true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("Projected-size proxy (bounds estimate): %.4f"), Issue.MaxRelativeSize), true)]
                    ]
                ]

                + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 5.0f)
                [
                    SNew(SBorder)
                    .Padding(7.0f)
                    .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("CostDriversHeader", "Shader Cost Drivers"))]
                        + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 3.0f, 0.0f, 0.0f)[CellText(FString::Printf(TEXT("Pixel instructions: %d   |   Vertex instructions: %d"), Issue.PixelShaderInstructions, Issue.VertexShaderInstructions), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("Pixel texture samples: %d   |   Vertex samples: %d   |   VT samples: %d   |   Samplers: %d"), Issue.PixelTextureSamples, Issue.VertexTextureSamples, Issue.VirtualTextureSamples, Issue.NumSamplers), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("UV scalars: %d   |   Interpolator scalars: %d   |   Material expressions: %d"), Issue.UVScalars, Issue.InterpolatorScalars, Issue.MaterialExpressions), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("Blend mode: %s   |   Two sided: %s   |   Static switches: %d"), *Issue.BlendMode, Issue.bTwoSided ? TEXT("Yes") : TEXT("No"), Issue.StaticSwitches), true)]
                        + SVerticalBox::Slot().AutoHeight()[CellText(Issue.CompactFindings, true)]
                        + SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("Static switches: %d (hover for states)"), Issue.StaticSwitches))).ToolTipText(FText::FromString(Issue.StaticSwitchStates))]
                        + SVerticalBox::Slot().AutoHeight()[CellText(FString::Printf(TEXT("Active textures: %d   |   Ref. Memory estimate: %s   |   Effective max size: %s"), Issue.TextureCount, *(Issue.bUsedTextureDataAvailable ? FormatBytes(Issue.TextureMemoryBytes) : FString(TEXT("Pending / N/A"))), *(Issue.MaxTextureDimension > 0 ? FString::Printf(TEXT("%d px"), Issue.MaxTextureDimension) : FString(TEXT("Unknown")))), true)]
                    ]
                ]
            ];

            if (!Issue.Alternatives.IsEmpty())
            {
            TSharedRef<SVerticalBox> Alternatives = SNew(SVerticalBox);
            Alternatives->AddSlot().AutoHeight().Padding(0.0f, 2.0f, 0.0f, 4.0f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.0f)[SNew(STextBlock).Text(LOCTEXT("OptionHeader", "Recommendation"))]
                + SHorizontalBox::Slot().FillWidth(2.0f)[SNew(STextBlock).Text(LOCTEXT("WhenHeader", "Use When"))]
                + SHorizontalBox::Slot().FillWidth(1.7f)[SNew(STextBlock).Text(LOCTEXT("BenefitHeader", "Why"))]
                + SHorizontalBox::Slot().FillWidth(1.7f)[SNew(STextBlock).Text(LOCTEXT("TradeoffHeader", "Trade-off"))]
            ];

            for (int32 AlternativeIndex = 0; AlternativeIndex < Issue.Alternatives.Num(); ++AlternativeIndex)
            {
                const FMOAAlternative& Alternative = Issue.Alternatives[AlternativeIndex];
                const FString OptionLabel = AlternativeIndex == 0
                    ? FString::Printf(TEXT("1. %s"), *Alternative.Name)
                    : FString::Printf(TEXT("%d. %s"), AlternativeIndex + 1, *Alternative.Name);

                Alternatives->AddSlot().AutoHeight().Padding(0.0f, 2.0f)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)[CellText(OptionLabel, true)]
                    + SHorizontalBox::Slot().FillWidth(2.0f).Padding(0.0f, 0.0f, 8.0f, 0.0f)[CellText(Alternative.UseWhen, true)]
                    + SHorizontalBox::Slot().FillWidth(1.7f).Padding(0.0f, 0.0f, 8.0f, 0.0f)[CellText(Alternative.Benefit, true)]
                    + SHorizontalBox::Slot().FillWidth(1.7f)[CellText(Alternative.Tradeoff, true)]
                ];
            }

            RowContent->AddSlot().AutoHeight().Padding(WExpand, 2.0f, 4.0f, 8.0f)
            [
                SNew(SBorder)
                .Padding(7.0f)
                .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                [
                    Alternatives
                ]
            ];
            }
        }

        IssuesBox->AddSlot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 4.0f)
        [
            SNew(SBorder)
            .Padding(0.0f)
            .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
            [
                RowContent
            ]
        ];
    }
}

TArray<int32> SMaterialOptimizationAdvisor::GetFilteredSortedIssueIndices() const
{
    TArray<int32> Indices;
    for (int32 Index = 0; Index < CurrentResult.Issues.Num(); ++Index)
    {
        if (PassesFilter(CurrentResult.Issues[Index]))
        {
            Indices.Add(Index);
        }
    }

    Indices.Sort([this](int32 AIndex, int32 BIndex)
    {
        const FMOAIssue& A = CurrentResult.Issues[AIndex];
        const FMOAIssue& B = CurrentResult.Issues[BIndex];
        int32 Comparison = 0;
        switch (SortColumn)
        {
        case ESortColumn::Material: Comparison = A.MaterialName.Compare(B.MaterialName, ESearchCase::IgnoreCase); break;
        case ESortColumn::SceneCost:
        {
            const float AC = A.bSceneGpuCostMeasured ? A.SceneGpuCostRawMs : -1.0f;
            const float BC = B.bSceneGpuCostMeasured ? B.SceneGpuCostRawMs : -1.0f;
            Comparison = FMath::IsNearlyEqual(AC, BC) ? 0 : (AC < BC ? -1 : 1);
            break;
        }
        case ESortColumn::Samples: Comparison = A.PixelTextureSamples - B.PixelTextureSamples; break;
        case ESortColumn::Memory: Comparison = A.TextureMemoryBytes == B.TextureMemoryBytes ? 0 : (A.TextureMemoryBytes < B.TextureMemoryBytes ? -1 : 1); break;
        case ESortColumn::Issue: Comparison = A.Issue.Compare(B.Issue, ESearchCase::IgnoreCase); break;
        case ESortColumn::Actors: Comparison = A.RelatedActors.Num() - B.RelatedActors.Num(); break;
        case ESortColumn::Priority:
        default: Comparison = A.PriorityScore - B.PriorityScore; break;
        }
        if (Comparison == 0) Comparison = A.PriorityScore - B.PriorityScore;
        return bSortAscending ? (Comparison < 0) : (Comparison > 0);
    });
    return Indices;
}

bool SMaterialOptimizationAdvisor::PassesFilter(const FMOAIssue& Issue) const
{
    const FString Priority = PriorityLabel(Issue.PriorityScore);
    const FString Filter = SelectedPriorityFilter.IsValid() ? *SelectedPriorityFilter : TEXT("All priorities");
    if (Filter == TEXT("High") && Priority != TEXT("HIGH")) return false;
    if (Filter == TEXT("Medium") && Priority != TEXT("MEDIUM")) return false;
    if (Filter == TEXT("Low") && Priority != TEXT("LOW")) return false;

    if (!SearchQuery.IsEmpty())
    {
        const FString Searchable = Issue.MaterialName + TEXT(" ") + Issue.BaseMaterialName + TEXT(" ")
            + Issue.Importance + TEXT(" ") + Issue.Exposure + TEXT(" ") + Issue.Issue + TEXT(" ") + Issue.TopAction;
        if (!Searchable.Contains(SearchQuery, ESearchCase::IgnoreCase)) return false;
    }
    return true;
}

FReply SMaterialOptimizationAdvisor::ToggleIssueExpanded(int32 IssueIndex)
{
    if (ExpandedIssueIndices.Contains(IssueIndex)) ExpandedIssueIndices.Remove(IssueIndex);
    else ExpandedIssueIndices.Add(IssueIndex);
    RebuildIssueRows();
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::ActivateIssueRow(int32 IssueIndex)
{
    FocusIssueInViewport(IssueIndex);
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::OpenIssueMaterial(int32 IssueIndex)
{
    if (!CurrentResult.Issues.IsValidIndex(IssueIndex) || !GEditor) return FReply::Handled();
    UMaterialInterface* Material = CurrentResult.Issues[IssueIndex].MaterialAsset.Get();
    if (IsValid(Material))
    {
        if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
        {
            AssetEditorSubsystem->OpenEditorForAsset(Material);
        }
    }
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::OpenIssueParentMaterial(int32 IssueIndex)
{
    if (!CurrentResult.Issues.IsValidIndex(IssueIndex) || !GEditor) return FReply::Handled();
    UMaterialInterface* ParentMaterial = CurrentResult.Issues[IssueIndex].ParentMaterialAsset.Get();
    if (IsValid(ParentMaterial))
    {
        if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
        {
            AssetEditorSubsystem->OpenEditorForAsset(ParentMaterial);
        }
    }
    return FReply::Handled();
}

FReply SMaterialOptimizationAdvisor::FocusIssueInViewport(int32 IssueIndex)
{
    if (!CurrentResult.Issues.IsValidIndex(IssueIndex) || !GEditor) return FReply::Handled();
    const FMOAIssue& Issue = CurrentResult.Issues[IssueIndex];

    AActor* FocusActor = nullptr;
    FVector ViewLocation = FVector::ZeroVector;
    bool bHasView = false;
    if (GCurrentLevelEditingViewportClient)
    {
        ViewLocation = GCurrentLevelEditingViewportClient->GetViewTransform().GetLocation();
        bHasView = true;
    }

    double BestDistanceSq = TNumericLimits<double>::Max();
    for (const TWeakObjectPtr<AActor>& WeakActor : Issue.RelatedActors)
    {
        AActor* Actor = WeakActor.Get();
        if (!IsValid(Actor)) continue;
        const double DistanceSq = bHasView ? FVector::DistSquared(ViewLocation, Actor->GetActorLocation()) : 0.0;
        if (!FocusActor || DistanceSq < BestDistanceSq)
        {
            FocusActor = Actor;
            BestDistanceSq = DistanceSq;
        }
    }

    if (FocusActor)
    {
        GEditor->SelectNone(false, true, false);
        GEditor->SelectActor(FocusActor, true, true, true);
        TArray<AActor*> FocusActors;
        FocusActors.Add(FocusActor);
        GEditor->MoveViewportCamerasToActor(FocusActors, true);
        GEditor->RedrawLevelEditingViewports(true);
    }
    return FReply::Handled();
}

void SMaterialOptimizationAdvisor::StartAutomaticSceneCostMeasurements()
{
    AutoSceneMeasureQueue.Reset();
    AutoSceneMeasureQueuePosition = 0;
    bAutoSceneMeasurementRunning = false;

    if (!bHasResult || CurrentResult.Issues.Num() == 0)
    {
        return;
    }

    TSet<FString> SeenContexts;
    for (int32 IssueIndex = 0; IssueIndex < CurrentResult.Issues.Num(); ++IssueIndex)
    {
        const FMOAIssue& Issue = CurrentResult.Issues[IssueIndex];
        UMaterialInterface* Material = Issue.MaterialAsset.Get();
        if (!IsValid(Material) || Issue.RelatedActors.Num() == 0)
        {
            continue;
        }

        // Scene Cost is a material-level measurement for the current analyzed scene/view.
        // Measure each material only once, even if it appears in multiple importance/exposure
        // contexts. Context still affects Priority, but it should not trigger duplicate GPU passes.
        const FString Key = Material->GetPathName();
        if (!SeenContexts.Contains(Key))
        {
            SeenContexts.Add(Key);
            AutoSceneMeasureQueue.Add(IssueIndex);
        }
    }

    if (StartNextAutomaticSceneCostMeasurement())
    {
        bAutoSceneMeasurementRunning = true;
        // Keep the existing Slate result rows intact throughout the A/B queue.
        // Analyze() already built the rows; rebuilding them here causes flicker.
        // Pace the measurement instead of forcing a continuous zero-interval redraw loop.
        // This keeps the editor responsive while still collecting fresh GPU frames.
        RegisterActiveTimer(0.03f, FWidgetActiveTimerDelegate::CreateSP(this, &SMaterialOptimizationAdvisor::TickSceneCostMeasurement));
    }
}

bool SMaterialOptimizationAdvisor::StartNextAutomaticSceneCostMeasurement()
{
    while (AutoSceneMeasureQueuePosition < AutoSceneMeasureQueue.Num())
    {
        const int32 IssueIndex = AutoSceneMeasureQueue[AutoSceneMeasureQueuePosition++];
        if (BeginSceneCostMeasurement(IssueIndex))
        {
            return true;
        }
    }

    bAutoSceneMeasurementRunning = false;
    AutoSceneMeasureQueue.Reset();
    AutoSceneMeasureQueuePosition = 0;
    // Refresh the full list once, after every completed A/B measurement has
    // updated the underlying data. This also updates High Priority totals.
    RefreshResults();
    return false;
}

bool SMaterialOptimizationAdvisor::BeginSceneCostMeasurement(int32 IssueIndex)
{
    if (bSceneMeasurementActive || !CurrentResult.Issues.IsValidIndex(IssueIndex))
    {
        return false;
    }

    const FMOAIssue& Issue = CurrentResult.Issues[IssueIndex];
    UMaterialInterface* TargetMaterial = Issue.MaterialAsset.Get();
    if (!IsValid(TargetMaterial))
    {
        return false;
    }

    MeasuredMaterialSlots.Reset();

    // Measure the material across its complete usage group in the analyzed scope.
    // A material may appear in several issue contexts (for example Hero and Standard);
    // collecting the union here avoids repeating the same A/B measurement. Geometry,
    // instance counts, visibility and batching remain unchanged; only slots using the
    // target material are temporarily replaced by UE's inexpensive default surface material.
    TSet<AActor*> UsageActors;
    for (const FMOAIssue& CandidateIssue : CurrentResult.Issues)
    {
        if (CandidateIssue.MaterialAsset.Get() != TargetMaterial)
        {
            continue;
        }

        for (const TWeakObjectPtr<AActor>& WeakActor : CandidateIssue.RelatedActors)
        {
            if (AActor* Actor = WeakActor.Get())
            {
                if (IsValid(Actor))
                {
                    UsageActors.Add(Actor);
                }
            }
        }
    }

    TSet<uint64> SeenSlots;
    for (AActor* Actor : UsageActors)
    {
        if (!IsValid(Actor))
        {
            continue;
        }

        TArray<UStaticMeshComponent*> Components;
        Actor->GetComponents<UStaticMeshComponent>(Components);
        for (UStaticMeshComponent* Component : Components)
        {
            if (!IsValid(Component) || !Component->IsRegistered() || !Component->IsVisible()
                || !VisibleViewportMeshComponents.Contains(Component))
            {
                continue;
            }

            for (int32 MaterialIndex = 0; MaterialIndex < Component->GetNumMaterials(); ++MaterialIndex)
            {
                const TSet<int32>* VisibleSlots = VisibleViewportMaterialSlots.Find(Component);
                if (!VisibleSlots || !VisibleSlots->Contains(MaterialIndex)) continue;
                UMaterialInterface* SlotMaterial = Component->GetMaterial(MaterialIndex);
                if (SlotMaterial != TargetMaterial)
                {
                    continue;
                }

                const uint64 SlotKey = HashCombineFast(GetTypeHash(Component), GetTypeHash(MaterialIndex));
                if (SeenSlots.Contains(SlotKey))
                {
                    continue;
                }
                SeenSlots.Add(SlotKey);

                FMeasuredMaterialSlotState& State = MeasuredMaterialSlots.AddDefaulted_GetRef();
                State.Component = Component;
                State.MaterialIndex = MaterialIndex;
                State.bHadOverride = Component->OverrideMaterials.IsValidIndex(MaterialIndex)
                    && Component->OverrideMaterials[MaterialIndex] != nullptr;
                State.OriginalMaterial = SlotMaterial;
            }
        }
    }

    if (MeasuredMaterialSlots.Num() == 0)
    {
        return false;
    }

    BaselineGpuSamples.Reset();
    BaselineMaterialGpuSamples.Reset();
    MeasuringIssueIndex = IssueIndex;
    SceneMeasurePhase = ESceneMeasurePhase::BaselineWarmup;
    SceneMeasureFrameCounter = 0;
    bSceneMeasurementActive = true;

    // Do not call RebuildIssueRows() here: this runs once per material and
    // previously destroyed/recreated all Slate rows during automatic scans.
    return true;
}

EActiveTimerReturnType SMaterialOptimizationAdvisor::TickSceneCostMeasurement(double InCurrentTime, float InDeltaTime)
{
    if (!bSceneMeasurementActive || !CurrentResult.Issues.IsValidIndex(MeasuringIssueIndex))
    {
        RestoreMeasuredMaterialSlots();
        bSceneMeasurementActive = false;
        SceneMeasurePhase = ESceneMeasurePhase::None;
        MeasuringIssueIndex = INDEX_NONE;
        return EActiveTimerReturnType::Stop;
    }

    // The v3.2 path used 8 warm-up + 24 sample frames for both A and B states
    // (64 forced redraws per material). A shorter median window is sufficient for
    // the Advisor's relative-priority signal and is much less disruptive in-editor.
    constexpr int32 WarmupFrames = 3;
    constexpr int32 SampleFrames = 9;

    if (GEditor)
    {
        GEditor->RedrawLevelEditingViewports(false);
    }

    switch (SceneMeasurePhase)
    {
    case ESceneMeasurePhase::BaselineWarmup:
        if (++SceneMeasureFrameCounter >= WarmupFrames)
        {
            SceneMeasureFrameCounter = 0;
            SceneMeasurePhase = ESceneMeasurePhase::BaselineSample;
        }
        break;

    case ESceneMeasurePhase::BaselineSample:
    {
        const float FrameMs = CurrentGpuFrameMs();
        if (FrameMs > 0.0f)
        {
            BaselineGpuSamples.Add(FrameMs);
        }
        if (++SceneMeasureFrameCounter >= SampleFrames)
        {
            ApplyBaselineMaterialToMeasuredSlots();
            SceneMeasureFrameCounter = 0;
            SceneMeasurePhase = ESceneMeasurePhase::BaselineMaterialWarmup;
        }
        break;
    }

    case ESceneMeasurePhase::BaselineMaterialWarmup:
        if (++SceneMeasureFrameCounter >= WarmupFrames)
        {
            SceneMeasureFrameCounter = 0;
            SceneMeasurePhase = ESceneMeasurePhase::BaselineMaterialSample;
        }
        break;

    case ESceneMeasurePhase::BaselineMaterialSample:
    {
        const float FrameMs = CurrentGpuFrameMs();
        if (FrameMs > 0.0f)
        {
            BaselineMaterialGpuSamples.Add(FrameMs);
        }
        if (++SceneMeasureFrameCounter >= SampleFrames)
        {
            FinishSceneCostMeasurement();
            return StartNextAutomaticSceneCostMeasurement()
                ? EActiveTimerReturnType::Continue
                : EActiveTimerReturnType::Stop;
        }
        break;
    }

    case ESceneMeasurePhase::None:
    default:
        break;
    }

    return EActiveTimerReturnType::Continue;
}

void SMaterialOptimizationAdvisor::ApplyBaselineMaterialToMeasuredSlots()
{
    UMaterialInterface* BaselineMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
    if (!IsValid(BaselineMaterial))
    {
        return;
    }

    for (FMeasuredMaterialSlotState& State : MeasuredMaterialSlots)
    {
        if (UMeshComponent* Component = State.Component.Get())
        {
            if (State.MaterialIndex >= 0 && State.MaterialIndex < Component->GetNumMaterials())
            {
                Component->SetMaterial(State.MaterialIndex, BaselineMaterial);
                Component->MarkRenderStateDirty();
            }
        }
    }

    if (GEditor)
    {
        GEditor->RedrawLevelEditingViewports(false);
    }
}

void SMaterialOptimizationAdvisor::RestoreMeasuredMaterialSlots()
{
    for (FMeasuredMaterialSlotState& State : MeasuredMaterialSlots)
    {
        if (UMeshComponent* Component = State.Component.Get())
        {
            if (State.MaterialIndex >= 0 && State.MaterialIndex < Component->GetNumMaterials())
            {
                UMaterialInterface* RestoreMaterial = State.bHadOverride ? State.OriginalMaterial.Get() : nullptr;
                Component->SetMaterial(State.MaterialIndex, RestoreMaterial);
                Component->MarkRenderStateDirty();
            }
        }
    }

    MeasuredMaterialSlots.Reset();
    if (GEditor)
    {
        GEditor->RedrawLevelEditingViewports(false);
    }
}

void SMaterialOptimizationAdvisor::FinishSceneCostMeasurement()
{
    if (!CurrentResult.Issues.IsValidIndex(MeasuringIssueIndex))
    {
        RestoreMeasuredMaterialSlots();
        bSceneMeasurementActive = false;
        SceneMeasurePhase = ESceneMeasurePhase::None;
        MeasuringIssueIndex = INDEX_NONE;
        return;
    }

    const FMOAIssue SourceIssue = CurrentResult.Issues[MeasuringIssueIndex];
    const float BaselineMs = Median(BaselineGpuSamples);
    const float BaselineMaterialMs = Median(BaselineMaterialGpuSamples);
    const bool bTimingAvailable = BaselineGpuSamples.Num() > 0 && BaselineMaterialGpuSamples.Num() > 0;
    const float RawSceneImpactMs = bTimingAvailable ? FMath::Max(0.0f, BaselineMs - BaselineMaterialMs) : 0.0f;
    const auto Spread = [](const TArray<float>& Samples, float Center)
    {
        TArray<float> Deviations;
        for (float Value : Samples) Deviations.Add(FMath::Abs(Value - Center));
        return Median(Deviations);
    };
    const float Noise = FMath::Max(0.05f, 3.0f * (Spread(BaselineGpuSamples, BaselineMs) + Spread(BaselineMaterialGpuSamples, BaselineMaterialMs)));
    const float TargetResolutionScale = GetTargetResolutionScale();
    const float SceneImpactMs = RawSceneImpactMs * TargetResolutionScale;

    RestoreMeasuredMaterialSlots();

    for (FMOAIssue& Issue : CurrentResult.Issues)
    {
        const bool bSameMaterial = Issue.MaterialAsset.Get() == SourceIssue.MaterialAsset.Get();
        if (!bSameMaterial)
        {
            continue;
        }

        if (bTimingAvailable)
        {
            Issue.bSceneGpuCostMeasured = true;
            Issue.SceneCostNoiseMs = Noise;
            Issue.SceneCostSignedDeltaMs = BaselineMs - BaselineMaterialMs;
            Issue.bSceneCostBelowNoise = BaselineGpuSamples.Num() < 6 || BaselineMaterialGpuSamples.Num() < 6 || Issue.SceneCostSignedDeltaMs <= Noise;
            Issue.SceneGpuCostRawMs = RawSceneImpactMs;
            Issue.SceneGpuCostScale = TargetResolutionScale;
            Issue.SceneGpuCostMs = SceneImpactMs;
            Issue.OriginalGpuMedianMs = BaselineMs;
            Issue.BaselineGpuMedianMs = BaselineMaterialMs;
            Issue.SceneGpuSampleCount = FMath::Min(BaselineGpuSamples.Num(), BaselineMaterialGpuSamples.Num());

            // Scene Cost is display-only; static analysis owns all decisions.
        }
    }

    bSceneMeasurementActive = false;
    SceneMeasurePhase = ESceneMeasurePhase::None;
    MeasuringIssueIndex = INDEX_NONE;
    BaselineGpuSamples.Reset();
    BaselineMaterialGpuSamples.Reset();

    // Do not rebuild the entire results table after every material measurement.
    // The queue performs one final rebuild when all measurements are complete.
    RecalculateHighPriorityCount();
}

float SMaterialOptimizationAdvisor::CurrentGpuFrameMs() const
{
    // GGPUFrameTime is deprecated and is not exported to external modules in
    // UE 5.6. Use the public RHI timing API instead. GPU index 0 is the primary
    // adapter used by the editor viewport in the normal single-GPU case.
    const uint32 GPUFrameCycles = RHIGetGPUFrameCycles(0);
    return GPUFrameCycles > 0 ? FPlatformTime::ToMilliseconds(GPUFrameCycles) : 0.0f;
}

float SMaterialOptimizationAdvisor::GetTargetResolutionScale() const
{
    if (Standards.TargetResolutionX <= 0 || Standards.TargetResolutionY <= 0)
    {
        return 1.0f;
    }

    if (!GCurrentLevelEditingViewportClient || !GCurrentLevelEditingViewportClient->Viewport)
    {
        return 1.0f;
    }

    const FIntPoint ViewportSize = GCurrentLevelEditingViewportClient->Viewport->GetSizeXY();
    if (ViewportSize.X <= 0 || ViewportSize.Y <= 0)
    {
        return 1.0f;
    }

    const double CurrentPixels = static_cast<double>(ViewportSize.X) * static_cast<double>(ViewportSize.Y);
    const double TargetPixels = static_cast<double>(Standards.TargetResolutionX) * static_cast<double>(Standards.TargetResolutionY);
    return static_cast<float>(FMath::Clamp(TargetPixels / CurrentPixels, 0.05, 20.0));
}

float SMaterialOptimizationAdvisor::Median(TArray<float> Values)
{
    if (Values.Num() == 0)
    {
        return 0.0f;
    }
    Values.Sort();
    const int32 Mid = Values.Num() / 2;
    if ((Values.Num() & 1) == 0)
    {
        return (Values[Mid - 1] + Values[Mid]) * 0.5f;
    }
    return Values[Mid];
}

FString SMaterialOptimizationAdvisor::SceneCostText(const FMOAIssue& Issue) const
{
    if (Issue.bSceneGpuCostMeasured)
    {
        return FString::Printf(TEXT("~%.2f ms%s"), Issue.SceneGpuCostRawMs, Issue.bSceneCostBelowNoise ? TEXT(" *") : TEXT(""));
    }
    return bAutoSceneMeasurementRunning ? TEXT("...") : TEXT("-");
}

FReply SMaterialOptimizationAdvisor::SortByColumn(ESortColumn Column)
{
    if (SortColumn == Column) bSortAscending = !bSortAscending;
    else
    {
        SortColumn = Column;
        bSortAscending = Column != ESortColumn::Priority;
    }
    RebuildIssueRows();
    return FReply::Handled();
}

TSharedRef<SWidget> SMaterialOptimizationAdvisor::MakeStringWidget(TSharedPtr<FString> Item) const
{
    return SNew(STextBlock).Text(FText::FromString(Item.IsValid() ? *Item : TEXT("")));
}

void SMaterialOptimizationAdvisor::OnImportanceChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo)
{
    if (NewValue.IsValid()) SelectedImportance = NewValue;
}

void SMaterialOptimizationAdvisor::OnExposureChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo)
{
    if (NewValue.IsValid()) SelectedExposure = NewValue;
}

void SMaterialOptimizationAdvisor::OnPriorityFilterChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type SelectInfo)
{
    if (NewValue.IsValid()) SelectedPriorityFilter = NewValue;
    if (bHasResult) RebuildIssueRows();
}

void SMaterialOptimizationAdvisor::OnSearchChanged(const FText& NewText)
{
    SearchQuery = NewText.ToString();
    if (bHasResult) RebuildIssueRows();
}

EMOAImportance SMaterialOptimizationAdvisor::SelectedImportanceEnum() const
{
    const FString Value = SelectedImportance.IsValid() ? *SelectedImportance : TEXT("Standard");
    if (Value == TEXT("Hero")) return EMOAImportance::Hero;
    if (Value == TEXT("Focal")) return EMOAImportance::Focal;
    if (Value == TEXT("Background")) return EMOAImportance::Background;
    return EMOAImportance::Standard;
}

EMOAExposure SMaterialOptimizationAdvisor::SelectedExposureEnum() const
{
    const FString Value = SelectedExposure.IsValid() ? *SelectedExposure : TEXT("Normal");
    if (Value == TEXT("Frequent")) return EMOAExposure::Frequent;
    if (Value == TEXT("Rare")) return EMOAExposure::Rare;
    return EMOAExposure::Normal;
}

FText SMaterialOptimizationAdvisor::GetSortHeaderText(const FString& Base, ESortColumn Column) const
{
    if (SortColumn != Column) return FText::FromString(Base);
    return FText::FromString(Base + (bSortAscending ? TEXT(" ASC") : TEXT(" DESC")));
}

#undef LOCTEXT_NAMESPACE
