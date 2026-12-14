#pragma once

#include "CoreMinimal.h"

class AActor;
class UMaterialInterface;
class UStaticMeshComponent;

enum class EMOASeverity : uint8
{
    High,
    Medium,
    Low
};

enum class EMOAImportance : uint8
{
    Hero,
    Focal,
    Standard,
    Background
};

enum class EMOAExposure : uint8
{
    Frequent,
    Normal,
    Rare
};

struct FMOAProjectStandards
{
    // Target conditions. Resolution is used only for a secondary estimate;
    // target FPS defines the project frame budget.
    int32 TargetResolutionX = 1920;
    int32 TargetResolutionY = 1080;
    int32 TargetFPS = 60;

    // Runtime / resource budgets.
    float SceneGpuCostWarningMs = 0.30f;
    float SceneGpuCostHighMs = 0.50f;
    int32 TextureMemoryWarningMB = 32;
    int32 TextureMemoryHighMB = 64;

    // Complexity guidelines. Exceeding these means "review", not automatically
    // "expensive". Actual priority can be increased by measured scene GPU impact.
    int32 PixelTextureSamplesGuideline = 16;
    int32 MaterialSlotsGuideline = 6;
    int32 MaterialExpressionsGuideline = 220;
    int32 MaxTextureDimension = 4096;
};

struct FMOAAlternative
{
    FString Name;
    FString UseWhen;
    FString Benefit;
    FString Tradeoff;
    int32 Score = 0;
};

struct FMOAIssue
{
    EMOASeverity Severity = EMOASeverity::Low;
    int32 BasePriorityScore = 0;
    int32 PriorityScore = 0;

    FString IssueKey;
    FString MaterialName;
    FString BaseMaterialName;
    FString Importance;
    FString Exposure;
    FString Issue;
    FString Metric;
    FString TopAction;
    FString StaticSwitchStates;
    FString UsageType;
    FString BlendMode;

    // UE-extracted cost drivers.
    int32 PixelShaderInstructions = 0;
    int32 VertexShaderInstructions = 0;
    int32 NumSamplers = 0;
    int32 VertexTextureSamples = 0;
    int32 PixelTextureSamples = 0;
    int32 VirtualTextureSamples = 0;
    int32 UVScalars = 0;
    int32 InterpolatorScalars = 0;
    int32 MaterialExpressions = 0;
    int32 StaticSwitches = 0;
    int32 TextureCount = 0;
    int64 TextureMemoryBytes = 0;
    int32 MaxTextureDimension = 0;
    int32 MaterialSlots = 0;

    // Usage context. Instance count is distinct from actor count so foliage / ISM
    // reuse is visible rather than being mistaken for thousands of independent actors.
    int32 InstanceCount = 0;
    int32 SlotUses = 0;
    double MinDistanceCm = 0.0;
    double MaxRelativeSize = 0.0;
    bool bUsesInstancing = false;
    bool bTwoSided = false;

    // Scene-level measurement. This is an A/B GPU-frame delta for the complete
    // usage group, not a universal per-material shader-time constant.
    bool bSceneGpuCostMeasured = false;
    bool bSceneCostBelowNoise = false;
    float SceneCostNoiseMs = 0.0f;
    float SceneCostSignedDeltaMs = 0.0f;
    FString VisibilityEvidence;
    FString LayerEvidence;
    FString TextureEvidence;
    bool bUsedTextureDataAvailable = false;
    FString PriorityEvidence;
    FString CompactFindings;
    FString ArtistContextSummary;
    FString ComplexityLabel;
    FString ReuseEvidence;
    int32 FindingCount = 1;
    int32 MaterialReuseCount = 0;
    int32 ParameterTextureCount = 0;
    float SceneGpuCostMs = 0.0f;          // target-resolution estimate (secondary, not used for priority)
    float SceneGpuCostRawMs = 0.0f;       // measured viewport A/B delta; primary Scene Cost value
    float SceneGpuCostScale = 1.0f;       // target pixels / viewport pixels
    float OriginalGpuMedianMs = 0.0f;     // UE-reported GPU frame median, original material state
    float BaselineGpuMedianMs = 0.0f;     // UE-reported GPU frame median, generic baseline state
    int32 SceneGpuSampleCount = 0;         // valid samples collected for each state (minimum of A/B)

    bool bMaterialInstance = false;
    bool bLayeredCandidate = false;
    bool bShaderLODOpportunity = false;

    TArray<FMOAAlternative> Alternatives;
    TArray<TWeakObjectPtr<AActor>> RelatedActors;
    TWeakObjectPtr<UMaterialInterface> MaterialAsset;
    TWeakObjectPtr<UMaterialInterface> ParentMaterialAsset;
};

struct FMOAMetrics
{
    int32 MaterialContexts = 0;
    int32 UniqueMaterials = 0;
    int32 MaterialInstances = 0;
    int32 LayeredCandidates = 0;
    int32 UniqueTextures = 0;
    int64 TextureMemoryBytes = 0;
    bool bTextureMemoryComplete = true;
    int32 HighPriorityIssues = 0;
};

struct FMOAAnalysisResult
{
    FMOAMetrics Metrics;
    TArray<FMOAIssue> Issues;
};

class FMaterialOptimizationAnalyzer
{
public:
    static FMOAAnalysisResult AnalyzeActors(
        const TArray<AActor*>& Actors,
        const FMOAProjectStandards& Standards,
        const TSet<const UStaticMeshComponent*>* VisibleComponents = nullptr,
        const TMap<const UStaticMeshComponent*, TSet<int32>>* VisibleMaterialSlots = nullptr);

    static EMOAImportance GetActorImportance(const AActor* Actor);
    static EMOAExposure GetActorExposure(const AActor* Actor);

    static FString ImportanceToString(EMOAImportance Importance);
    static FString ExposureToString(EMOAExposure Exposure);
    static FString SeverityToString(EMOASeverity Severity);
};
