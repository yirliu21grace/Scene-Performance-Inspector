#include "MaterialOptimizationAnalyzer.h"

#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "GameFramework/Actor.h"
#include "LevelEditorViewport.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "RHI.h"
#include "MaterialShared.h"
#include "HAL/IConsoleManager.h"
#include "Engine/TextureDefines.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunctionMaterialLayer.h"

namespace MOA
{
    static const FName ImportanceHeroTag(TEXT("MOA_Importance_Hero"));
    static const FName ImportanceFocalTag(TEXT("MOA_Importance_Focal"));
    static const FName ImportanceBackgroundTag(TEXT("MOA_Importance_Background"));
    static const FName ImportanceStandardTag(TEXT("MOA_Importance_Standard"));

    static const FName ExposureFrequentTag(TEXT("MOA_Exposure_Frequent"));
    static const FName ExposureRareTag(TEXT("MOA_Exposure_Rare"));
    static const FName ExposureNormalTag(TEXT("MOA_Exposure_Normal"));

    struct FViewContext
    {
        bool bValid = false;
        FVector Location = FVector::ZeroVector;
    };

    struct FRawMaterialStats
    {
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
        FString ComplexityLabel;
        int32 TotalSlotUses = 0;
        int32 SamplePriorityBase = 0;
        int32 MemoryPriorityBase = 0;
        int32 ExpressionPriorityBase = 0;
        TArray<UMaterialFunctionInterface*> FunctionDependencies;
        int32 SharedLayerCount = 0;
        int32 SharedFunctionCount = 0;
        FString ReuseEvidence;
        int32 TextureCount = 0;
        int32 CubeTextureCount = 0;
        int32 MaskTextureCount = 0;
        int32 ParameterTextureCount = 0;
        bool bUsedTextureDataAvailable = false;
        FString LayerEvidence;
        FString TextureEvidence;
        TArray<FString> EnabledFeatures;
        int64 TextureMemoryBytes = 0;
        int32 SharedReferenceCount = 0;
        int64 UsedTextureMemoryBytes = 0;
        int32 MaxTextureDimension = 0;
        int32 UsedMaxTextureDimension = 0;
        bool bMaterialInstance = false;
        bool bLayeredCandidate = false;
        bool bTwoSided = false;
        FString BlendMode;
        FString BaseMaterialName;
        FString StaticSwitchStates;
        TWeakObjectPtr<UMaterialInterface> MaterialAsset;
        TWeakObjectPtr<UMaterialInterface> BaseMaterialAsset;
        TArray<UTexture*> Textures;
    };

    struct FMaterialContextUsage
    {
        UMaterialInterface* Material = nullptr;
        EMOAImportance Importance = EMOAImportance::Standard;
        EMOAExposure Exposure = EMOAExposure::Normal;
        int32 SlotUses = 0;
        int32 MaxSlotsOnComponent = 0;
        int32 InstanceCount = 0;
        bool bUsesInstancing = false;
        bool bHasMultipleMeshLODs = false;
        double MinDistanceCm = TNumericLimits<double>::Max();
        double MaxRelativeSize = 0.0;
        TArray<TWeakObjectPtr<AActor>> Actors;
    };

    static FViewContext GetViewContext()
    {
        FViewContext Result;
        FLevelEditorViewportClient* Client = GCurrentLevelEditingViewportClient;
        if (!Client && GEditor)
        {
            const TArray<FLevelEditorViewportClient*>& Clients = GEditor->GetLevelViewportClients();
            for (FLevelEditorViewportClient* Candidate : Clients)
            {
                if (Candidate)
                {
                    Client = Candidate;
                    break;
                }
            }
        }

        if (Client)
        {
            Result.bValid = true;
            Result.Location = Client->GetViewTransform().GetLocation();
        }
        return Result;
    }

    static EMOASeverity SeverityFromValue(int64 Value, int64 Warning, int64 High)
    {
        if (Value >= High)
        {
            return EMOASeverity::High;
        }
        if (Value >= Warning)
        {
            return EMOASeverity::Medium;
        }
        return EMOASeverity::Low;
    }

    static int32 SeverityScore(EMOASeverity Severity)
    {
        switch (Severity)
        {
        case EMOASeverity::High: return 200;
        case EMOASeverity::Medium: return 120;
        case EMOASeverity::Low:
        default: return 60;
        }
    }

    static int32 GuidelinePriorityScore(int32 Value, int32 Guideline)
    {
        const double Limit = FMath::Max(1, Guideline);
        return 125 + static_cast<int32>(FMath::Clamp((Value - Limit) / Limit * 100.0, 0.0, 100.0));
    }

    static int32 MemoryPriorityScore(double ValueMB, int32 WarnMB, int32 HighMB)
    {
        const double Warn = FMath::Max(1, WarnMB);
        const double High = FMath::Max(Warn, static_cast<double>(HighMB));
        if (ValueMB >= High)
            return 170 + static_cast<int32>(FMath::Clamp((ValueMB - High) / High * 40.0, 0.0, 40.0));
        return 110 + static_cast<int32>(FMath::Clamp((ValueMB - Warn) / FMath::Max(1.0, High - Warn) * 50.0, 0.0, 50.0));
    }

    static int32 ReusePriorityAdjustment(int32 Uses, int32 SharedLayers)
    {
        const int32 MaterialAdjustment = Uses < 8 ? 0 : -20;
        return MaterialAdjustment - FMath::Min(20, FMath::Max(0, SharedLayers) * 10);
    }

    static int32 ApplyHeroPriorityProtection(int32 Score, bool bHasHero)
    {
        if (Score <= 0 || !bHasHero) return Score;
        return FMath::Clamp(static_cast<int32>(Score * 0.35), 1, 124);
    }

    static int32 ContextAdjustment(EMOAImportance Importance, EMOAExposure Exposure, double MinDistanceCm, double MaxRelativeSize)
    {
        int32 Score = 0;
        switch (Importance)
        {
        case EMOAImportance::Background: Score += 30; break;
        case EMOAImportance::Standard: Score += 10; break;
        case EMOAImportance::Focal: Score -= 5; break;
        case EMOAImportance::Hero: Score -= 20; break;
        }

        switch (Exposure)
        {
        case EMOAExposure::Frequent: Score += 20; break;
        case EMOAExposure::Rare: Score -= 10; break;
        case EMOAExposure::Normal:
        default: break;
        }

        if (MinDistanceCm < TNumericLimits<double>::Max())
        {
            if (MaxRelativeSize > 0.0 && MaxRelativeSize < 0.02)
            {
                Score += 15;
            }
            else if (MaxRelativeSize > 0.0 && MaxRelativeSize < 0.05)
            {
                Score += 8;
            }
        }
        return Score;
    }


    static FString BlendModeToString(EBlendMode BlendMode)
    {
        // Avoid UMaterial::GetBlendModeString here: in UE 5.6 it is callable from
        // headers but is not exported for external editor modules, which causes
        // an unresolved external at link time. Keep this small mapping local.
        switch (BlendMode)
        {
        case BLEND_Opaque:         return TEXT("Opaque");
        case BLEND_Masked:         return TEXT("Masked");
        case BLEND_Translucent:    return TEXT("Translucent");
        case BLEND_Additive:       return TEXT("Additive");
        case BLEND_Modulate:       return TEXT("Modulate");
        case BLEND_AlphaComposite: return TEXT("AlphaComposite");
        case BLEND_AlphaHoldout:   return TEXT("AlphaHoldout");
        default:                   return TEXT("Unknown");
        }
    }

    static bool HasLayerKeyword(const FString& Value)
    {
        static const TCHAR* Keywords[] = {
            TEXT("layer"), TEXT("blend"), TEXT("damage"), TEXT("wear"), TEXT("dirt"),
            TEXT("detail"), TEXT("moss"), TEXT("dust"), TEXT("paint"), TEXT("mask")
        };

        for (const TCHAR* Keyword : Keywords)
        {
            if (Value.Contains(Keyword, ESearchCase::IgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    static FRawMaterialStats BuildRawStats(UMaterialInterface* Material)
    {
        FRawMaterialStats Out;
        if (!IsValid(Material))
        {
            return Out;
        }

        Out.bMaterialInstance = Cast<UMaterialInstance>(Material) != nullptr;
        Out.MaterialAsset = Material;
        Out.BlendMode = BlendModeToString(Material->GetBlendMode());
        Out.bTwoSided = Material->IsTwoSided();
        UMaterial* BaseMaterial = Material->GetMaterial();
        Out.BaseMaterialAsset = BaseMaterial;
        Out.BaseMaterialName = IsValid(BaseMaterial) ? BaseMaterial->GetName() : TEXT("-");

        const FMaterialStatistics Statistics = UMaterialEditingLibrary::GetStatistics(Material);
        Out.PixelShaderInstructions = FMath::Max(0, Statistics.NumPixelShaderInstructions);
        Out.VertexShaderInstructions = FMath::Max(0, Statistics.NumVertexShaderInstructions);
        Out.NumSamplers = FMath::Max(0, Statistics.NumSamplers);
        Out.VertexTextureSamples = FMath::Max(0, Statistics.NumVertexTextureSamples);
        Out.PixelTextureSamples = FMath::Max(0, Statistics.NumPixelTextureSamples);
        Out.VirtualTextureSamples = FMath::Max(0, Statistics.NumVirtualTextureSamples);
        Out.UVScalars = FMath::Max(0, Statistics.NumUVScalars);
        Out.InterpolatorScalars = FMath::Max(0, Statistics.NumInterpolatorScalars);

        if (IsValid(BaseMaterial))
        {
            Out.MaterialExpressions = UMaterialEditingLibrary::GetNumMaterialExpressions(BaseMaterial);
        }

        TArray<FName> StaticSwitchNames;
        UMaterialEditingLibrary::GetStaticSwitchParameterNames(Material, StaticSwitchNames);
        Out.StaticSwitches = StaticSwitchNames.Num();

        TArray<FString> SwitchStateStrings;
        SwitchStateStrings.Reserve(StaticSwitchNames.Num());
        UMaterialInstanceConstant* MaterialInstanceConstant = Cast<UMaterialInstanceConstant>(Material);
        for (const FName& SwitchName : StaticSwitchNames)
        {
            bool bEnabled = false;
            if (MaterialInstanceConstant)
            {
                bEnabled = UMaterialEditingLibrary::GetMaterialInstanceStaticSwitchParameterValue(
                    MaterialInstanceConstant, SwitchName, EMaterialParameterAssociation::GlobalParameter);
            }
            else if (IsValid(BaseMaterial))
            {
                bEnabled = UMaterialEditingLibrary::GetMaterialDefaultStaticSwitchParameterValue(BaseMaterial, SwitchName);
            }
            if (bEnabled) Out.EnabledFeatures.Add(SwitchName.ToString());
            SwitchStateStrings.Add(FString::Printf(TEXT("%s=%s"), *SwitchName.ToString(), bEnabled ? TEXT("On") : TEXT("Off")));
        }
        Out.StaticSwitchStates = SwitchStateStrings.Num() > 0
            ? FString::Join(SwitchStateStrings, TEXT(", "))
            : TEXT("None");

        // Query only the current compiled permutation; never substitute parameter
        // references or all-quality dependency unions for active texture bindings.
        const IConsoleVariable* QualityVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialQualityLevel"));
        const int32 QualityValue = QualityVariable ? QualityVariable->GetInt() : static_cast<int32>(EMaterialQualityLevel::High);
        const EMaterialQualityLevel::Type Quality = static_cast<EMaterialQualityLevel::Type>(FMath::Clamp(QualityValue, 0, static_cast<int32>(EMaterialQualityLevel::Num) - 1));
        // UE 5.8 resources are keyed by shader platform, not merely feature level.
        // IsComplete() spans more resources than the current rendering permutation
        // and must not block an otherwise usable current-platform shader map.
        FMaterialResource* Resource = Material->GetMaterialResource(GMaxRHIShaderPlatform, Quality);
        if (!Resource || !Resource->GetGameThreadShaderMap())
        {
            FMaterialResource* QualityIndependent = Material->GetMaterialResource(GMaxRHIShaderPlatform, EMaterialQualityLevel::Num);
            if (QualityIndependent && QualityIndependent->GetGameThreadShaderMap()) Resource = QualityIndependent;
        }
        const bool bResourceFound = Resource != nullptr;
        const bool bShaderMapFound = Resource && Resource->GetGameThreadShaderMap();
        const bool bCompiledReady = bShaderMapFound;
        TArray<UTexture*> Candidates;
        TArray<TArray<int32>> BindingIndices;
        if (bCompiledReady) Material->GetUsedTexturesAndIndices(Candidates, BindingIndices, Quality, GMaxRHIShaderPlatform);
        bool bBindingsResolved = bCompiledReady;
        int32 UndefinedBindingCount = 0;
        int32 UnsupportedOrSizeFailureCount = 0;
        for (int32 Index = 0; Index < Candidates.Num(); ++Index)
        {
            if (!IsValid(Candidates[Index])) continue;
            if (!BindingIndices.IsValidIndex(Index) || BindingIndices[Index].IsEmpty())
            {
                bBindingsResolved = false;
                ++UndefinedBindingCount;
                continue;
            }
            bool bHasBinding = false;
            for (int32 Binding : BindingIndices[Index]) if (Binding >= 0) { bHasBinding = true; break; }
            if (bHasBinding) Out.Textures.AddUnique(Candidates[Index]);
            else { bBindingsResolved = false; ++UndefinedBindingCount; }
        }
        Out.bUsedTextureDataAvailable = bBindingsResolved;
        Out.ParameterTextureCount = 0; // Inactive parameter references are deliberately not collected.
        for (UTexture* Texture : Out.Textures)
        {
            Texture->UpdateCachedLODBias();
            // Virtual texture physical pools are shared, so this material cannot
            // be assigned a reliable per-texture full-mip GPU footprint here.
            const UTexture2D* Texture2D = Cast<UTexture2D>(Texture);
            const bool bUnsupportedVT = Texture2D && Texture2D->VirtualTextureStreaming;
            const int64 ResourceBytes = bUnsupportedVT ? 0 : static_cast<int64>(Texture->CalcTextureMemorySizeEnum(TMC_AllMipsBiased));
            if (bUnsupportedVT || ResourceBytes <= 0)
            {
                Out.bUsedTextureDataAvailable = false;
                ++UnsupportedOrSizeFailureCount;
            }
            Out.TextureMemoryBytes += ResourceBytes;
            Out.UsedTextureMemoryBytes += ResourceBytes;
            if (Texture->CompressionSettings == TC_Masks && Texture->IsA<UTexture2D>()) ++Out.MaskTextureCount;
            // Use publicly callable dimensions and the virtual combined-bias
            // accessor; Blueprint_GetBuiltTextureSize is not exported to plugins
            // by every supported engine build.
            const int32 CombinedBias = FMath::Clamp(Texture->GetCachedLODBias(), 0, 30);
            int32 Dimension = 0;
            if (Texture2D)
                Dimension = FMath::Max(1, FMath::Max(Texture2D->GetSizeX(), Texture2D->GetSizeY()) >> CombinedBias);
            else if (const UTextureCube* Cube = Cast<UTextureCube>(Texture))
                Dimension = FMath::Max(1, Cube->GetSizeX() >> CombinedBias);
            Out.MaxTextureDimension = FMath::Max(Out.MaxTextureDimension, Dimension);
            Out.UsedMaxTextureDimension = Out.MaxTextureDimension;
            if (Texture->IsA<UTextureCube>()) ++Out.CubeTextureCount;
        }
        Out.TextureCount = Out.Textures.Num();
        Out.TextureEvidence = FString::Printf(TEXT("Compiled texture bindings | quality %d | feature level %d | active textures %d | %s. Biased full-mip GPU estimate; shared textures count once per material, not exclusive/resident VRAM."),
            QualityValue, static_cast<int32>(GMaxRHIFeatureLevel), Out.TextureCount,
            Out.bUsedTextureDataAvailable ? TEXT("complete") : !bCompiledReady ? TEXT("shader compile/resource pending; reanalyze after completion") : TEXT("incomplete binding/size data or virtual texture; memory unavailable"));
        UE_LOG(LogTemp, Display, TEXT("MOA_MEMORY %s | platform=%d quality=%d resource=%d shaderMap=%d candidates=%d indexArrays=%d undefinedBindings=%d sizeOrVTFailures=%d active=%d complete=%d | %s"),
            *Material->GetPathName(), static_cast<int32>(GMaxRHIShaderPlatform), QualityValue,
            bResourceFound ? 1 : 0, bShaderMapFound ? 1 : 0, Candidates.Num(), BindingIndices.Num(),
            UndefinedBindingCount, UnsupportedOrSizeFailureCount, Out.TextureCount, Out.bUsedTextureDataAvailable ? 1 : 0, *Out.TextureEvidence);
        Out.bLayeredCandidate = false;
        bool bLayerNode = false;
        if (IsValid(BaseMaterial))
        {
            for (UMaterialExpression* Expression : BaseMaterial->GetExpressions())
                if (IsValid(Expression) && Expression->IsA<UMaterialExpressionMaterialAttributeLayers>())
                    bLayerNode = true;
        }
        TArray<FString> LayerSwitches;
        for (const FString& Feature : Out.EnabledFeatures)
            if (Feature.Contains(TEXT("Layer"), ESearchCase::IgnoreCase)
                || Feature.Contains(TEXT("Vertex Blend"), ESearchCase::IgnoreCase)
                || Feature.Contains(TEXT("VertexBlend"), ESearchCase::IgnoreCase))
                LayerSwitches.Add(Feature);
        Out.bLayeredCandidate = bLayerNode || !LayerSwitches.IsEmpty();
        Out.LayerEvidence = bLayerNode ? TEXT("Material Attribute Layers node present; compiled activity not verified")
            : !LayerSwitches.IsEmpty() ? TEXT("Custom layering hints from enabled switches: ") + FString::Join(LayerSwitches, TEXT(", "))
            : TEXT("No dedicated layer node or enabled layer-switch hints detected; custom layering may still exist");

        Material->GetDependentFunctions(Out.FunctionDependencies);
        return Out;
    }

    static void AddAlternative(TArray<FMOAAlternative>& Alternatives, const FString& Name, const FString& UseWhen,
        const FString& Benefit, const FString& Tradeoff, int32 Score)
    {
        FMOAAlternative& Alternative = Alternatives.AddDefaulted_GetRef();
        Alternative.Name = Name;
        Alternative.UseWhen = UseWhen;
        Alternative.Benefit = Benefit;
        Alternative.Tradeoff = Tradeoff;
        Alternative.Score = Score;
    }

    static void BuildAlternatives(const FString& IssueKey, const FRawMaterialStats& Raw, const FMaterialContextUsage& Usage,
        TArray<FMOAAlternative>& OutAlternatives)
    {
        const bool bLowImportance = Usage.Importance == EMOAImportance::Background || Usage.Importance == EMOAImportance::Standard;
        const bool bFarOrSmall = Usage.MaxRelativeSize > 0.0 && Usage.MaxRelativeSize < 0.035;

        if (IssueKey == TEXT("MaterialComplexity") || IssueKey == TEXT("TextureSamples") || IssueKey == TEXT("ShaderLOD") || IssueKey == TEXT("RuntimeCheck"))
        {
            if (!Raw.EnabledFeatures.IsEmpty())
                AddAlternative(OutAlternatives, TEXT("Review Enabled Features"),
                    TEXT("Enabled: ") + FString::Join(Raw.EnabledFeatures, TEXT(", ")) + TEXT(". Check which are visually necessary; enabled does not prove expensive or removable."),
                    TEXT("Disabled compile-time branches may reduce shader work."),
                    TEXT("Requires visual validation; existing switches do not prove a removable expensive feature."), 90);
            if (bFarOrSmall && bLowImportance && Usage.bHasMultipleMeshLODs)
                AddAlternative(OutAlternatives, TEXT("Simpler LOD Material"),
                    TEXT("Multiple mesh LODs exist and the projected-size proxy is small."),
                    TEXT("A simpler material may reduce work at lower LODs."),
                    TEXT("Verify projected size and LOD transitions in the target camera."), 95);
            if (Raw.bLayeredCandidate)
                AddAlternative(OutAlternatives, TEXT("Review Layer Baking"),
                    TEXT("Layer evidence: ") + Raw.LayerEvidence + TEXT(". Confirm the layers are static and bakeable."),
                    TEXT("Baking suitable static layers may simplify the runtime shader."),
                    TEXT("Adds textures and removes runtime layer flexibility."), 80);
            if (OutAlternatives.IsEmpty())
                AddAlternative(OutAlternatives, TEXT("Inspect Compiled Shader"),
                    TEXT("A static complexity threshold was exceeded, but no specific removable feature was confirmed."),
                    TEXT("Identifies the operations responsible before changing the material."),
                    TEXT("Requires inspection of the compiled material and visual validation."), 70);
        }

        if (IssueKey == TEXT("TextureSize") && Raw.MaxTextureDimension > 0)
            AddAlternative(OutAlternatives, TEXT("Review Texture Resolution / LOD Bias"),
                TEXT("A known texture dimension exceeds the configured project limit; check texel density and texture type."),
                TEXT("Reducing unnecessary resolution may lower resource memory."),
                TEXT("Cube/HDR textures may need their resolution; validate reflections and background quality."), 90);

        if (IssueKey == TEXT("TextureSamples") && Raw.MaskTextureCount >= 2)
            AddAlternative(OutAlternatives, TEXT("Review Mask Channel Packing"),
                TEXT("At least two 2D textures use Masks compression; verify channel compatibility and sampling UVs."),
                TEXT("Compatible masks may share texture fetches after shader changes."),
                TEXT("Compression settings alone do not prove the channels can be packed; inspect before editing."), 80);

        if (IssueKey == TEXT("TextureMemory"))
        {
            AddAlternative(OutAlternatives, TEXT("Review Referenced Texture Budget"),
                FString::Printf(TEXT("%d active textures; %d shared by other scanned materials. Check effective resolution and visual quality before changing assets."), Raw.TextureCount, Raw.SharedReferenceCount),
                TEXT("Identifies memory that could be reduced without treating shared references as exclusive VRAM."),
                TEXT("Reducing shared or HDR/cube textures can affect other assets and visual quality."), 90);
            if (Raw.UsedMaxTextureDimension > 0)
                AddAlternative(OutAlternatives, TEXT("Check Active Texture Resolution"),
                    TEXT("Resource-used texture data is available. Compare texel density and visual importance before adjusting resolution or LOD bias."),
                    TEXT("May reduce resource memory if excess resolution is confirmed."),
                    TEXT("Known dimensions alone do not prove resolution is excessive."), 75);
        }

        if (IssueKey == TEXT("LowReuse"))
        {
            AddAlternative(OutAlternatives,
                TEXT("Material Instance"),
                TEXT("The visual difference can be expressed through parameters while the shader structure stays the same."),
                TEXT("Improves reuse of a shared master and makes project-wide changes easier to manage."),
                TEXT("Does not reduce cost if the underlying master shader remains expensive."),
                100);
        }

        if (IssueKey == TEXT("MaterialSlots"))
        {
            AddAlternative(OutAlternatives,
                TEXT("Consolidate Material Sections"),
                TEXT("Several sections can share a layered master, trim sheet, atlas, or masks."),
                TEXT("Reduces material-section and draw submission overhead."),
                TEXT("May reduce per-section authoring freedom and can require UV/material restructuring."),
                100);

            AddAlternative(OutAlternatives,
                TEXT("Material Instance"),
                TEXT("Separate slots exist mainly for parameter variation rather than different shader structure."),
                TEXT("Keeps visual variation while standardizing the shading setup."),
                TEXT("Does not merge sections by itself; mesh/material assignment may still need restructuring."),
                74);
        }

        OutAlternatives.Sort([](const FMOAAlternative& A, const FMOAAlternative& B)
        {
            return A.Score > B.Score;
        });
    }

    static void AddIssue(FMOAAnalysisResult& Result, const FString& IssueKey, EMOASeverity Severity,
        const FRawMaterialStats& Raw, const FMaterialContextUsage& Usage, const FString& Issue,
        const FString& Metric, int64 MetricValue, bool bShaderLODOpportunity)
    {
        FMOAIssue& NewIssue = Result.Issues.AddDefaulted_GetRef();
        NewIssue.Severity = Severity;
        NewIssue.LayerEvidence = Raw.LayerEvidence;
        NewIssue.TextureEvidence = Raw.TextureEvidence;
        NewIssue.bUsedTextureDataAvailable = Raw.bUsedTextureDataAvailable;
        NewIssue.ParameterTextureCount = Raw.ParameterTextureCount;
        NewIssue.IssueKey = IssueKey;
        NewIssue.ComplexityLabel = Raw.ComplexityLabel;
        NewIssue.MaterialReuseCount = Raw.TotalSlotUses;
        NewIssue.ReuseEvidence = Raw.ReuseEvidence;
        int32 CostBase = SeverityScore(Severity);
        if (IssueKey == TEXT("TextureSamples")) CostBase = Raw.SamplePriorityBase;
        else if (IssueKey == TEXT("TextureMemory")) CostBase = Raw.MemoryPriorityBase;
        else if (IssueKey == TEXT("MaterialComplexity")) CostBase = Raw.ExpressionPriorityBase;
        const bool bSimpleCubeReference = IssueKey == TEXT("TextureMemory")
            && Raw.TextureCount > 0 && Raw.CubeTextureCount == Raw.TextureCount
            && Raw.ComplexityLabel == TEXT("LOW");
        // Cube references can reasonably serve a dedicated environment use.
        // Type evidence is not proof of sky/background intent, so keep the
        // budget finding and limit only this memory-only prioritization signal.
        if (bSimpleCubeReference) CostBase = FMath::Min(160, CostBase);
        const int32 ReuseAdjustment = ReusePriorityAdjustment(Raw.TotalSlotUses, Raw.SharedLayerCount);
        const int32 ArtistAdjustment = FMath::Clamp(ContextAdjustment(
            Usage.Importance, Usage.Exposure, Usage.MinDistanceCm, Usage.MaxRelativeSize), -15, 15);
        NewIssue.BasePriorityScore = FMath::Max(1, CostBase + ReuseAdjustment + ArtistAdjustment);
        NewIssue.PriorityScore = NewIssue.BasePriorityScore;
        NewIssue.PriorityEvidence = FString::Printf(TEXT("Score %d = threshold-exceedance base %d + reuse adjustment %+d + artist/context adjustment %+d. No singleton-use penalty. Unknown layer reuse adds no penalty or discount. Scene Cost excluded. %s"),
            NewIssue.PriorityScore, CostBase, ReuseAdjustment, ArtistAdjustment, *Raw.ReuseEvidence);
        if (bSimpleCubeReference)
            NewIssue.PriorityEvidence += TEXT(" Simple cube-only reference set: memory review base capped at 160; dedicated environment use is plausible but not confirmed. WARN/HIGH budget severity is unchanged.");

        NewIssue.MaterialName = IsValid(Usage.Material) ? Usage.Material->GetName() : TEXT("Unknown Material");
        NewIssue.BaseMaterialName = Raw.BaseMaterialName;
        NewIssue.Importance = FMaterialOptimizationAnalyzer::ImportanceToString(Usage.Importance);
        NewIssue.Exposure = FMaterialOptimizationAnalyzer::ExposureToString(Usage.Exposure);
        NewIssue.Issue = Issue;
        NewIssue.Metric = Metric;
        const int32 MetricSeparator = Metric.Find(TEXT(";"));
        const FString ShortMetric = MetricSeparator == INDEX_NONE ? Metric : Metric.Left(MetricSeparator);
        NewIssue.CompactFindings = IssueKey == TEXT("TextureSamples") ? TEXT("Samples: ") + ShortMetric
            : IssueKey == TEXT("TextureMemory") ? TEXT("Memory: ") + ShortMetric
            : Issue + TEXT(" | ") + ShortMetric;
        NewIssue.PixelShaderInstructions = Raw.PixelShaderInstructions;
        NewIssue.VertexShaderInstructions = Raw.VertexShaderInstructions;
        NewIssue.NumSamplers = Raw.NumSamplers;
        NewIssue.VertexTextureSamples = Raw.VertexTextureSamples;
        NewIssue.PixelTextureSamples = Raw.PixelTextureSamples;
        NewIssue.VirtualTextureSamples = Raw.VirtualTextureSamples;
        NewIssue.UVScalars = Raw.UVScalars;
        NewIssue.InterpolatorScalars = Raw.InterpolatorScalars;
        NewIssue.MaterialExpressions = Raw.MaterialExpressions;
        NewIssue.StaticSwitches = Raw.StaticSwitches;
        NewIssue.TextureCount = Raw.TextureCount;
        NewIssue.TextureMemoryBytes = Raw.TextureMemoryBytes;
        NewIssue.MaxTextureDimension = Raw.MaxTextureDimension;
        NewIssue.MaterialSlots = Usage.MaxSlotsOnComponent;
        NewIssue.InstanceCount = Usage.InstanceCount;
        NewIssue.SlotUses = Usage.SlotUses;
        NewIssue.MinDistanceCm = Usage.MinDistanceCm < TNumericLimits<double>::Max() ? Usage.MinDistanceCm : 0.0;
        NewIssue.MaxRelativeSize = Usage.MaxRelativeSize;
        NewIssue.bUsesInstancing = Usage.bUsesInstancing;
        NewIssue.UsageType = Usage.bUsesInstancing ? TEXT("Instanced / Foliage") : TEXT("Static Mesh");
        NewIssue.bMaterialInstance = Raw.bMaterialInstance;
        NewIssue.bLayeredCandidate = Raw.bLayeredCandidate;
        NewIssue.bShaderLODOpportunity = bShaderLODOpportunity;
        NewIssue.StaticSwitchStates = Raw.StaticSwitchStates;
        NewIssue.BlendMode = Raw.BlendMode;
        NewIssue.bTwoSided = Raw.bTwoSided;
        NewIssue.RelatedActors = Usage.Actors;
        NewIssue.MaterialAsset = Usage.Material;
        if (Raw.BaseMaterialAsset.IsValid() && Raw.BaseMaterialAsset.Get() != Usage.Material)
        {
            NewIssue.ParentMaterialAsset = Raw.BaseMaterialAsset;
        }

        BuildAlternatives(IssueKey, Raw, Usage, NewIssue.Alternatives);
        NewIssue.TopAction = NewIssue.Alternatives.Num() > 0 ? NewIssue.Alternatives[0].Name : TEXT("Review material setup");
    }
}

FMOAAnalysisResult FMaterialOptimizationAnalyzer::AnalyzeActors(
    const TArray<AActor*>& Actors, const FMOAProjectStandards& Standards,
    const TSet<const UStaticMeshComponent*>* VisibleComponents,
    const TMap<const UStaticMeshComponent*, TSet<int32>>* VisibleMaterialSlots)
{
    FMOAAnalysisResult Result;
    const MOA::FViewContext View = MOA::GetViewContext();

    TMap<FString, MOA::FMaterialContextUsage> ContextUsage;
    TMap<UMaterialInterface*, MOA::FRawMaterialStats> RawStatsCache;
    TSet<UMaterialInterface*> UniqueMaterials;
    TSet<UTexture*> UniqueTextures;

    for (AActor* Actor : Actors)
    {
        if (!IsValid(Actor))
        {
            continue;
        }

        const EMOAImportance Importance = GetActorImportance(Actor);
        const EMOAExposure Exposure = GetActorExposure(Actor);

        TArray<UStaticMeshComponent*> Components;
        Actor->GetComponents<UStaticMeshComponent>(Components);

        for (UStaticMeshComponent* Component : Components)
        {
            if (!IsValid(Component) || !Component->IsRegistered() || !Component->IsVisible()
                || (VisibleComponents && !VisibleComponents->Contains(Component)))
            {
                continue;
            }

            const int32 NumMaterials = Component->GetNumMaterials();
            const bool bHasMultipleLODs = Component->GetStaticMesh() && Component->GetStaticMesh()->GetNumLODs() > 1;
            const FVector Center = Component->Bounds.Origin;
            const double Radius = FMath::Max<double>(Component->Bounds.SphereRadius, 1.0);
            const double Distance = View.bValid ? FVector::Distance(View.Location, Center) : TNumericLimits<double>::Max();
            const double RelativeSize = View.bValid ? Radius / FMath::Max(Distance, 1.0) : 0.0;
            UInstancedStaticMeshComponent* InstancedComponent = Cast<UInstancedStaticMeshComponent>(Component);
            const int32 ComponentInstanceCount = InstancedComponent ? FMath::Max(0, InstancedComponent->GetInstanceCount()) : 1;
            TSet<UMaterialInterface*> InstanceCountedMaterials;

            for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
            {
                if (VisibleMaterialSlots)
                {
                    const TSet<int32>* Slots = VisibleMaterialSlots->Find(Component);
                    if (!Slots || !Slots->Contains(MaterialIndex)) continue;
                }
                UMaterialInterface* Material = Component->GetMaterial(MaterialIndex);
                if (!IsValid(Material))
                {
                    continue;
                }

                UniqueMaterials.Add(Material);
                const FString Key = FString::Printf(TEXT("%s|%d|%d"), *Material->GetPathName(),
                    static_cast<int32>(Importance), static_cast<int32>(Exposure));

                MOA::FMaterialContextUsage& Usage = ContextUsage.FindOrAdd(Key);
                Usage.Material = Material;
                Usage.Importance = Importance;
                Usage.Exposure = Exposure;
                Usage.SlotUses++;
                Usage.MaxSlotsOnComponent = FMath::Max(Usage.MaxSlotsOnComponent, NumMaterials);
                Usage.bUsesInstancing |= InstancedComponent != nullptr;
                if (!InstanceCountedMaterials.Contains(Material))
                {
                    Usage.InstanceCount += ComponentInstanceCount;
                    InstanceCountedMaterials.Add(Material);
                }
                Usage.bHasMultipleMeshLODs |= bHasMultipleLODs;
                Usage.MinDistanceCm = FMath::Min(Usage.MinDistanceCm, Distance);
                Usage.MaxRelativeSize = FMath::Max(Usage.MaxRelativeSize, RelativeSize);
                Usage.Actors.AddUnique(Actor);
            }
        }
    }

    Result.Metrics.MaterialContexts = ContextUsage.Num();
    Result.Metrics.UniqueMaterials = UniqueMaterials.Num();

    for (UMaterialInterface* Material : UniqueMaterials)
    {
        MOA::FRawMaterialStats Raw = MOA::BuildRawStats(Material);
        Raw.SamplePriorityBase = MOA::GuidelinePriorityScore(Raw.PixelTextureSamples, Standards.PixelTextureSamplesGuideline);
        Raw.ExpressionPriorityBase = MOA::GuidelinePriorityScore(Raw.MaterialExpressions, Standards.MaterialExpressionsGuideline);
        Raw.MemoryPriorityBase = MOA::MemoryPriorityScore(Raw.TextureMemoryBytes / (1024.0 * 1024.0), Standards.TextureMemoryWarningMB, Standards.TextureMemoryHighMB);
        Raw.ComplexityLabel = Raw.PixelTextureSamples > Standards.PixelTextureSamplesGuideline
            || Raw.MaterialExpressions > Standards.MaterialExpressionsGuideline ? TEXT("HIGH") : TEXT("LOW");
        for (const TPair<FString, MOA::FMaterialContextUsage>& Context : ContextUsage)
            if (Context.Value.Material == Material) Raw.TotalSlotUses += Context.Value.SlotUses;
        if (!Raw.bUsedTextureDataAvailable) Result.Metrics.bTextureMemoryComplete = false;
        RawStatsCache.Add(Material, Raw);
        if (Raw.bMaterialInstance)
        {
            Result.Metrics.MaterialInstances++;
        }
        if (Raw.bLayeredCandidate)
        {
            Result.Metrics.LayeredCandidates++;
        }
        for (UTexture* Texture : Raw.Textures)
        {
            if (IsValid(Texture))
            {
                UniqueTextures.Add(Texture);
            }
        }
    }

    Result.Metrics.UniqueTextures = UniqueTextures.Num();
    for (UTexture* Texture : UniqueTextures)
    {
        const UTexture2D* Texture2D = Cast<UTexture2D>(Texture);
        if (Texture2D && Texture2D->VirtualTextureStreaming)
        {
            Result.Metrics.bTextureMemoryComplete = false;
            continue;
        }
        const int64 Bytes = Texture->CalcTextureMemorySizeEnum(TMC_AllMipsBiased);
        if (Bytes <= 0) Result.Metrics.bTextureMemoryComplete = false;
        Result.Metrics.TextureMemoryBytes += Bytes;
    }

    // Sharing is evaluated across distinct material assets in this scan, not
    // actor instances. This still does not establish exclusive global VRAM.
    TMap<UTexture*, int32> TextureMaterialUsers;
    for (const TPair<UMaterialInterface*, MOA::FRawMaterialStats>& Entry : RawStatsCache)
    {
        TSet<UTexture*> SeenReferences;
        for (UTexture* Texture : Entry.Value.Textures)
            if (IsValid(Texture) && !SeenReferences.Contains(Texture))
            {
                SeenReferences.Add(Texture);
                ++TextureMaterialUsers.FindOrAdd(Texture);
            }
    }
    for (TPair<UMaterialInterface*, MOA::FRawMaterialStats>& Entry : RawStatsCache)
    {
        TSet<UTexture*> SeenReferences;
        for (UTexture* Texture : Entry.Value.Textures)
            if (IsValid(Texture) && !SeenReferences.Contains(Texture))
            {
                SeenReferences.Add(Texture);
                if (TextureMaterialUsers.FindRef(Texture) > 1) ++Entry.Value.SharedReferenceCount;
            }
    }

    TMap<UMaterialFunctionInterface*, TSet<UMaterialInterface*>> FunctionUsers;
    for (const TPair<UMaterialInterface*, MOA::FRawMaterialStats>& Entry : RawStatsCache)
        for (UMaterialFunctionInterface* Function : Entry.Value.FunctionDependencies)
            if (IsValid(Function)) FunctionUsers.FindOrAdd(Function).Add(Entry.Key);
    for (TPair<UMaterialInterface*, MOA::FRawMaterialStats>& Entry : RawStatsCache)
    {
        TSet<UMaterialFunctionInterface*> SeenFunctions;
        TArray<FString> SharedLayers;
        for (UMaterialFunctionInterface* Function : Entry.Value.FunctionDependencies)
            if (IsValid(Function) && !SeenFunctions.Contains(Function))
            {
                SeenFunctions.Add(Function);
                const TSet<UMaterialInterface*>* Users = FunctionUsers.Find(Function);
                if (Users && Users->Num() > 1)
                {
                    ++Entry.Value.SharedFunctionCount;
                    if (Function->IsA<UMaterialFunctionMaterialLayer>())
                    {
                        ++Entry.Value.SharedLayerCount;
                        SharedLayers.Add(Function->GetName());
                    }
                }
            }
        Entry.Value.ReuseEvidence = FString::Printf(TEXT("Material: %d slot uses in scan (one use alone is not a defect); shared dedicated layer references: %d; shared function dependencies (including dedicated layers): %d. %s"),
            Entry.Value.TotalSlotUses, Entry.Value.SharedLayerCount, Entry.Value.SharedFunctionCount,
            SharedLayers.IsEmpty() ? TEXT("No shared dedicated layer reference confirmed. Custom layers, layer instances and compiled activity may be unresolved; shared textures alone do not prove layer reuse.")
                : *FString::Join(SharedLayers, TEXT(", ")));
    }

    for (const TPair<FString, MOA::FMaterialContextUsage>& Pair : ContextUsage)
    {
        const MOA::FMaterialContextUsage& Usage = Pair.Value;
        if (!IsValid(Usage.Material))
        {
            continue;
        }

        const MOA::FRawMaterialStats* RawPtr = RawStatsCache.Find(Usage.Material);
        if (!RawPtr)
        {
            continue;
        }
        const MOA::FRawMaterialStats& Raw = *RawPtr;

        // Complexity signals are guidelines only. They explain where to look,
        // but they do not claim that a material is expensive on their own.
        if (Raw.PixelTextureSamples > Standards.PixelTextureSamplesGuideline)
        {
            const EMOASeverity SampleSeverity = EMOASeverity::High;
            MOA::AddIssue(Result, TEXT("TextureSamples"), SampleSeverity, Raw, Usage,
                TEXT("Texture sample count above project guideline"),
                FString::Printf(TEXT("%d samples / guideline %d; %d slot uses; projected bounds %.3f. Static review heuristic, not a measured GPU bottleneck."), Raw.PixelTextureSamples, Standards.PixelTextureSamplesGuideline, Usage.SlotUses, Usage.MaxRelativeSize),
                Raw.PixelTextureSamples, false);
        }

        const int64 WarnBytes = static_cast<int64>(FMath::Max(1, Standards.TextureMemoryWarningMB)) * 1024ll * 1024ll;
        const int64 HighBytes = static_cast<int64>(FMath::Max(Standards.TextureMemoryWarningMB, Standards.TextureMemoryHighMB)) * 1024ll * 1024ll;
        if (Raw.bUsedTextureDataAvailable && Raw.TextureMemoryBytes >= WarnBytes)
        {
            const EMOASeverity MemorySeverity = Raw.TextureMemoryBytes >= HighBytes ? EMOASeverity::High : EMOASeverity::Medium;
            MOA::AddIssue(Result, TEXT("TextureMemory"), MemorySeverity,
                Raw, Usage, Raw.TextureMemoryBytes >= HighBytes ? TEXT("Active texture memory exceeds HIGH budget") : TEXT("Active texture memory exceeds WARN budget"),
                FString::Printf(TEXT("%.1f MB active estimate / WARN %d MB / HIGH %d MB; %d of %d active textures shared in scan. Biased full-mip estimate, not resident/exclusive VRAM."),
                    Raw.TextureMemoryBytes / (1024.0 * 1024.0), Standards.TextureMemoryWarningMB, Standards.TextureMemoryHighMB,
                    Raw.SharedReferenceCount, Raw.TextureCount), Raw.TextureMemoryBytes, false);
        }

        if (Raw.bUsedTextureDataAvailable && Raw.UsedMaxTextureDimension > Standards.MaxTextureDimension)
        {
            MOA::AddIssue(Result, TEXT("TextureSize"), EMOASeverity::Low, Raw, Usage,
                TEXT("Texture resolution above project guideline"),
                FString::Printf(TEXT("Resource-used max %d px / guideline %d px"), Raw.UsedMaxTextureDimension, Standards.MaxTextureDimension),
                Raw.UsedMaxTextureDimension, false);
        }

        if (Usage.MaxSlotsOnComponent >= Standards.MaterialSlotsGuideline)
        {
            MOA::AddIssue(Result, TEXT("MaterialSlots"), EMOASeverity::Low, Raw, Usage,
                TEXT("Material slot count above project guideline"),
                FString::Printf(TEXT("%d slots / guideline %d"), Usage.MaxSlotsOnComponent, Standards.MaterialSlotsGuideline),
                Usage.MaxSlotsOnComponent, false);
        }

        if (Raw.MaterialExpressions >= Standards.MaterialExpressionsGuideline)
        {
            MOA::AddIssue(Result, TEXT("MaterialComplexity"), EMOASeverity::Low, Raw, Usage,
                TEXT("Material graph complexity above project guideline"),
                FString::Printf(TEXT("%d expressions / guideline %d"), Raw.MaterialExpressions, Standards.MaterialExpressionsGuideline),
                Raw.MaterialExpressions, false);
        }

        if (!Raw.bMaterialInstance && Raw.TotalSlotUses <= 1 && Raw.SharedLayerCount == 0
            && !Raw.bLayeredCandidate && Raw.MaterialExpressions > Standards.MaterialExpressionsGuideline)
        {
            MOA::AddIssue(Result, TEXT("LowReuse"), EMOASeverity::Medium, Raw, Usage,
                TEXT("Low reuse standalone material"),
                TEXT("1 use in analyzed scope"), 1, false);
        }

        const bool bLowImportance = Usage.Importance == EMOAImportance::Background || Usage.Importance == EMOAImportance::Standard;
        const bool bFarOrSmall = Usage.MaxRelativeSize > 0.0 && Usage.MaxRelativeSize < 0.035;
        const bool bComplex = Raw.bLayeredCandidate
            || Raw.PixelTextureSamples >= Standards.PixelTextureSamplesGuideline
            || Raw.MaterialExpressions >= Standards.MaterialExpressionsGuideline;

        if (Usage.bHasMultipleMeshLODs && bLowImportance && bFarOrSmall && bComplex)
        {
            MOA::AddIssue(Result, TEXT("ShaderLOD"), EMOASeverity::Medium, Raw, Usage,
                TEXT("Shader LOD opportunity"),
                TEXT("Complex material on distant / lower-importance asset"),
                Raw.PixelTextureSamples, true);
        }

        // A material can still be costly even when none of the static guidelines are exceeded
        // (for example masked foliage with heavy overdraw). Keep one low-priority runtime check
        // row for every material context so Scene GPU Impact can be measured directly.
        bool bHasContextIssue = false;
        for (const FMOAIssue& ExistingIssue : Result.Issues)
        {
            if (ExistingIssue.MaterialAsset.Get() == Usage.Material
                && ExistingIssue.Importance == FMaterialOptimizationAnalyzer::ImportanceToString(Usage.Importance)
                && ExistingIssue.Exposure == FMaterialOptimizationAnalyzer::ExposureToString(Usage.Exposure))
            {
                bHasContextIssue = true;
                break;
            }
        }
        if (!bHasContextIssue)
        {
            MOA::AddIssue(Result, TEXT("StaticSummary"), EMOASeverity::Low, Raw, Usage,
                TEXT("No static issues detected"),
                TEXT("No configured static threshold exceeded"), 0, false);
            FMOAIssue& Summary = Result.Issues.Last();
            Summary.BasePriorityScore = 0;
            Summary.PriorityScore = 0;
            Summary.PriorityEvidence = TEXT("No configured static threshold exceeded; no optimization priority assigned.");
            Summary.Alternatives.Reset();
            Summary.TopAction = TEXT("No action required by configured static checks");
        }
    }

    TArray<FMOAIssue> MaterialRows;
    TMap<UMaterialInterface*, int32> RowByMaterial;
    TMap<UMaterialInterface*, TSet<FString>> CountedContexts;
    TMap<UMaterialInterface*, TSet<FString>> FindingKeys;
    for (const FMOAIssue& Finding : Result.Issues)
    {
        UMaterialInterface* Material = Finding.MaterialAsset.Get();
        const FString ContextKey = Finding.Importance + TEXT("|") + Finding.Exposure;
        int32* Existing = RowByMaterial.Find(Material);
        if (!Existing)
        {
            const int32 Index = MaterialRows.Add(Finding);
            RowByMaterial.Add(Material, Index);
            CountedContexts.FindOrAdd(Material).Add(ContextKey);
            FindingKeys.FindOrAdd(Material).Add(Finding.IssueKey);
            MaterialRows[Index].FindingCount = Finding.IssueKey == TEXT("StaticSummary") ? 0 : 1;
            MaterialRows[Index].Metric = Finding.Importance + TEXT(" / ") + Finding.Exposure + TEXT(": ") + Finding.Issue + TEXT(" — ") + Finding.Metric;
            continue;
        }
        FMOAIssue& Row = MaterialRows[*Existing];
        if (!CountedContexts.FindOrAdd(Material).Contains(ContextKey))
        {
            CountedContexts.FindOrAdd(Material).Add(ContextKey);
            Row.SlotUses += Finding.SlotUses;
            Row.InstanceCount += Finding.InstanceCount;
            Row.MinDistanceCm = FMath::Min(Row.MinDistanceCm, Finding.MinDistanceCm);
            Row.MaxRelativeSize = FMath::Max(Row.MaxRelativeSize, Finding.MaxRelativeSize);
        }
        for (const TWeakObjectPtr<AActor>& Actor : Finding.RelatedActors) Row.RelatedActors.AddUnique(Actor);
        if (Finding.IssueKey != TEXT("StaticSummary"))
        {
            if (!FindingKeys.FindOrAdd(Material).Contains(Finding.IssueKey))
                Row.CompactFindings = Row.FindingCount == 0 ? Finding.CompactFindings : Row.CompactFindings + TEXT("\n") + Finding.CompactFindings;
            Row.Metric += TEXT("\n") + Finding.Importance + TEXT(" / ") + Finding.Exposure + TEXT(": ") + Finding.Issue + TEXT(" — ") + Finding.Metric;
            if (!FindingKeys.FindOrAdd(Material).Contains(Finding.IssueKey))
            {
                FindingKeys.FindOrAdd(Material).Add(Finding.IssueKey);
                Row.Issue = Row.FindingCount == 0 ? Finding.Issue : Row.Issue + TEXT("; ") + Finding.Issue;
                ++Row.FindingCount;
            }
            if (Row.IssueKey == TEXT("StaticSummary")) Row.IssueKey = Finding.IssueKey;
        }
        if (Finding.PriorityScore > Row.PriorityScore)
        {
            Row.PriorityScore = Finding.PriorityScore;
            Row.BasePriorityScore = Finding.BasePriorityScore;
            Row.PriorityEvidence = Finding.PriorityEvidence;
            Row.Importance = Finding.Importance;
            Row.Exposure = Finding.Exposure;
        }
        if (MOA::SeverityScore(Finding.Severity) > MOA::SeverityScore(Row.Severity)) Row.Severity = Finding.Severity;
        for (const FMOAAlternative& Alternative : Finding.Alternatives)
        {
            bool bExists = false;
            for (const FMOAAlternative& Current : Row.Alternatives)
                if (Current.Name == Alternative.Name && Current.UseWhen == Alternative.UseWhen) { bExists = true; break; }
            if (!bExists) Row.Alternatives.Add(Alternative);
        }
    }
    for (FMOAIssue& Row : MaterialRows)
    {
        if (Row.FindingCount > 0)
        {
            const int32 MultipleFindingAdjustment = FMath::Min(20, (Row.FindingCount - 1) * 10);
            Row.BasePriorityScore += MultipleFindingAdjustment;
            Row.PriorityScore = Row.BasePriorityScore;
            Row.PriorityEvidence += FString::Printf(TEXT(" Combined distinct findings: %d; additional adjustment +%d. Final score: %d."), Row.FindingCount, MultipleFindingAdjustment, Row.PriorityScore);
        }
        int32 HeroCount = 0, FocalCount = 0, StandardCount = 0, BackgroundCount = 0;
        int32 FrequentCount = 0, NormalCount = 0, RareCount = 0;
        for (const TWeakObjectPtr<AActor>& WeakActor : Row.RelatedActors)
            if (const AActor* Actor = WeakActor.Get())
            {
                switch (GetActorImportance(Actor))
                {
                    case EMOAImportance::Hero: ++HeroCount; break;
                    case EMOAImportance::Focal: ++FocalCount; break;
                    case EMOAImportance::Background: ++BackgroundCount; break;
                    default: ++StandardCount; break;
                }
                switch (GetActorExposure(Actor))
                {
                    case EMOAExposure::Frequent: ++FrequentCount; break;
                    case EMOAExposure::Rare: ++RareCount; break;
                    default: ++NormalCount; break;
                }
            }
        // The shared material must preserve every Hero use. Standard uses cannot
        // overwrite the user's Hero protection when rows are merged.
        Row.Importance = HeroCount > 0 ? TEXT("Hero") : FocalCount > 0 ? TEXT("Focal")
            : StandardCount > 0 ? TEXT("Standard") : TEXT("Background");
        Row.Exposure = FrequentCount > 0 ? TEXT("Frequent") : NormalCount > 0 ? TEXT("Normal") : TEXT("Rare");
        TArray<FString> ImportanceCounts, ExposureCounts;
        if (HeroCount) ImportanceCounts.Add(FString::Printf(TEXT("Hero %d"), HeroCount));
        if (FocalCount) ImportanceCounts.Add(FString::Printf(TEXT("Focal %d"), FocalCount));
        if (StandardCount) ImportanceCounts.Add(FString::Printf(TEXT("Standard %d"), StandardCount));
        if (BackgroundCount) ImportanceCounts.Add(FString::Printf(TEXT("Background %d"), BackgroundCount));
        if (FrequentCount) ExposureCounts.Add(FString::Printf(TEXT("Frequent %d"), FrequentCount));
        if (NormalCount) ExposureCounts.Add(FString::Printf(TEXT("Normal %d"), NormalCount));
        if (RareCount) ExposureCounts.Add(FString::Printf(TEXT("Rare %d"), RareCount));
        Row.ArtistContextSummary = TEXT("Actor contexts: ") + FString::Join(ImportanceCounts, TEXT(" / "))
            + TEXT(" | ") + FString::Join(ExposureCounts, TEXT(" / "));
        const int32 BeforeHeroProtection = Row.PriorityScore;
        Row.PriorityScore = MOA::ApplyHeroPriorityProtection(Row.PriorityScore, HeroCount > 0);
        Row.BasePriorityScore = Row.PriorityScore;
        if (HeroCount > 0 && Row.FindingCount > 0)
            Row.PriorityEvidence += FString::Printf(TEXT(" Hero protection after aggregation: %d -> %d (LOW). Shared material affects %d Hero actors. Findings/budget severity unchanged."), BeforeHeroProtection, Row.PriorityScore, HeroCount);
        Row.Alternatives.Sort([](const FMOAAlternative& A, const FMOAAlternative& B){ return A.Score > B.Score; });
        UE_LOG(LogTemp, Display, TEXT("MOA_ANALYSIS %s | %s | %s | %s"), *Row.MaterialName, *Row.PriorityEvidence, *Row.Metric, *Row.TextureEvidence);
        Row.TopAction = Row.Alternatives.IsEmpty() ? TEXT("No recommendation") : Row.Alternatives[0].Name;
    }
    Result.Issues = MoveTemp(MaterialRows);

    Result.Issues.Sort([](const FMOAIssue& A, const FMOAIssue& B)
    {
        return A.PriorityScore > B.PriorityScore;
    });

    for (const FMOAIssue& Issue : Result.Issues)
    {
        if (Issue.PriorityScore >= 190)
        {
            Result.Metrics.HighPriorityIssues++;
        }
    }

    return Result;
}

EMOAImportance FMaterialOptimizationAnalyzer::GetActorImportance(const AActor* Actor)
{
    if (!Actor)
    {
        return EMOAImportance::Standard;
    }
    if (Actor->Tags.Contains(MOA::ImportanceHeroTag)) return EMOAImportance::Hero;
    if (Actor->Tags.Contains(MOA::ImportanceFocalTag)) return EMOAImportance::Focal;
    if (Actor->Tags.Contains(MOA::ImportanceBackgroundTag)) return EMOAImportance::Background;
    return EMOAImportance::Standard;
}

EMOAExposure FMaterialOptimizationAnalyzer::GetActorExposure(const AActor* Actor)
{
    if (!Actor)
    {
        return EMOAExposure::Normal;
    }
    if (Actor->Tags.Contains(MOA::ExposureFrequentTag)) return EMOAExposure::Frequent;
    if (Actor->Tags.Contains(MOA::ExposureRareTag)) return EMOAExposure::Rare;
    return EMOAExposure::Normal;
}

FString FMaterialOptimizationAnalyzer::ImportanceToString(EMOAImportance Importance)
{
    switch (Importance)
    {
    case EMOAImportance::Hero: return TEXT("Hero");
    case EMOAImportance::Focal: return TEXT("Focal");
    case EMOAImportance::Background: return TEXT("Background");
    case EMOAImportance::Standard:
    default: return TEXT("Standard");
    }
}

FString FMaterialOptimizationAnalyzer::ExposureToString(EMOAExposure Exposure)
{
    switch (Exposure)
    {
    case EMOAExposure::Frequent: return TEXT("Frequent");
    case EMOAExposure::Rare: return TEXT("Rare");
    case EMOAExposure::Normal:
    default: return TEXT("Normal");
    }
}

FString FMaterialOptimizationAnalyzer::SeverityToString(EMOASeverity Severity)
{
    switch (Severity)
    {
    case EMOASeverity::High: return TEXT("HIGH");
    case EMOASeverity::Medium: return TEXT("MEDIUM");
    case EMOASeverity::Low:
    default: return TEXT("LOW");
    }
}
