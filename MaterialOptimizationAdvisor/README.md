# Environment Profiler Tool

**An Unreal Engine editor plugin for environment performance analysis and artist-facing optimization.**

Developed as part of my MFA thesis in Game Development at SCAD, the tool bridges the gap between technical rendering data and practical optimization decisions for environment artists.

The current implementation, originally named **Material Optimization Advisor**, focuses on material-related rendering costs and their impact within a scene.

**Engine:** Unreal Engine 5.8 · **Language:** C++ · **Type:** Editor Plugin

## Overview

Identifying an expensive material is only one part of environment optimization. Artists also need to understand where a material is used, how it contributes to scene cost, and whether optimizing it could compromise the intended visual result.

The tool consolidates material statistics, scene usage, estimated texture memory, and artist-defined context into an editor-based analysis workflow. It helps artists identify optimization candidates, assess their relative priority, and compare performance before and after making changes.

## Core Features

| Feature | Description |
| --- | --- |
| Material Analysis | Inspects shader instruction counts, texture samples, active texture bindings, and material usage. |
| Scene Context | Groups shared material usage across actors and retains information about the visual importance of those actors. |
| Texture Memory Estimation | Estimates the effective full-mip memory footprint of textures used by the current compiled material permutation, accounting for LOD bias and shared textures. |
| Optimization Priority | Combines material findings and artist-defined context into a weighted priority score rather than ranking every expensive material equally. |
| Artist Context | Supports Hero, Focal, Standard, and Background importance levels to preserve visual intent when evaluating optimization candidates. |
| Scene Cost Comparison | Samples scene cost for before-and-after evaluation independently of the priority score. |
| Optimization Workflow | Presents consolidated findings in the editor to help artists identify, investigate, and reassess materials. |

## Workflow

1. **Define context** — Assign visual importance to selected actors where appropriate.
2. **Analyze** — Scan scene materials and collect available rendering and texture statistics.
3. **Investigate** — Review material usage, findings, and optimization priorities.
4. **Optimize** — Adjust relevant material or texture settings while preserving visual quality.
5. **Validate** — Reanalyze the scene and compare measured scene cost against the baseline.

## Technical Approach

The plugin separates three types of information:

- **Material metrics:** Shader instruction counts, texture sampling, and estimated active texture memory.
- **Scene context:** Material sharing, actor importance, and available scene usage information.
- **Performance validation:** Comparative scene-cost sampling, kept separate from the heuristic priority score.

Texture memory is estimated from active bindings in the current compiled material permutation, using the current material quality and shader platform. Shared textures are deduplicated, and mip bias is taken into account. Missing or unresolved data is reported as pending or unavailable rather than replaced with speculative values.

When actors share a material, the highest visual importance is preserved in the combined row. Hero usage therefore reduces the optimization priority of that shared material, while its underlying performance findings remain visible.

## Installation

1. Close Unreal Engine.
2. Place the plugin folder in your project's `Plugins/` directory.
3. Regenerate project files if required and build the editor target using a compatible Unreal Engine 5.8 C++ toolchain.
4. Open the project and enable the plugin if it is not already enabled.

The current distribution is source-based. A matching Unreal Engine installation and C++ development environment are required.

## Scope and Limitations

- The tool focuses on environment-related material optimization; it is not a replacement for Unreal Insights, GPU profiling, or platform-specific performance analysis.
- The priority score is a decision-support heuristic, not a measurement of actual GPU cost.
- Texture memory represents an effective full-mip estimate, not current streaming residency or exclusive VRAM usage.
- Scene visibility analysis has camera-rectangle and picking limitations and does not guarantee accurate final-render occlusion.
- Scene cost is comparative and should be evaluated under controlled test conditions.
- Some recent fixes remain pending full Unreal Engine compilation and in-editor verification.

## Project Status

**In development.** The project is evolving from a material optimization advisor toward a broader, scene-focused environment profiling workflow.

Developed by **Grace (Yiran) Liu**.
