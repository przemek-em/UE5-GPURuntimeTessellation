# GPU Runtime Tessellation - Changelog

## 2026-10-02 - CDLOD geomorphing and balanced quadtree selection

Adds two scalar-heightfield CDLOD choices to the existing GPU Tessellation component and an improved quadtree selector. The earlier quadtree remains selectable as a legacy fallback, with its saved enum name/value preserved. Implementation details, settings, research references, and limitations are in [CDLOD_QUADTREE_FINDINGS.md](../CDLOD_QUADTREE_FINDINGS.md).

This entry compares the plugin with the `BeforeCDLOD` snapshot taken immediately before this investigation, after the 2026-10-01 renderer/tiled work. The source/shader changes comprise **7 added files, 8 modified files, and no removals**. Module build rules and the plugin manifest remain unchanged. The supplied `GPURuntimeTessellation-BeforeChanges` folder is the earlier baseline for the preceding changelog entry.

### Added

- **CDLOD Patches (Geomorphing):** balanced adaptive quadtree leaves draw a shared regular GPU grid. Per-draw patch/camera state controls distance-based vertex morphing; height is resampled after XY moves onto the parent lattice. Coarse-neighbor edges complete the required first morph stage, including under constrained leaf budgets.
- **CDLOD Single Grid:** one fixed grid over the existing component's heightmap, with multiple nested morph stages. It provides geomorphing without reducing submitted vertex/triangle counts at distance.
- **CDLOD controls:** grid quads, finest morph-end distance in world centimeters, successive distance ratio, morph-start ratio, and single-grid morph-stage count. Adaptive patches reuse root counts, depth, leaf budget, and culling controls.
- **Shared vertex evaluation:** material, position-only depth, normal-only, and shadow paths use the same CDLOD height/morph function. Per-view data is collector-owned; geometry buffers are retained as the camera moves.
- **Quadtree Patches (Balanced):** a separate selectable mode with complete root coverage, bounds-distance selection, and atomic refinement/balancing. Both balanced selection and CDLOD reserve all roots when the configured cap is too small and preserve a maximum one-level difference along neighboring edges.
- **Three automation tests:** balanced coverage, GPU geomorph readback, and rendered CDLOD depth. Existing normal-transform and offscreen-shadow tests also cover the new modes.
- **Investigation documentation:** audit of the existing quadtree, implementation scope, limitations, and starting settings/resolution calculations for the reported 40.96 km terrain. The earlier quadtree completion proposal links to the current findings.

### Fixed and changed

- New balanced selection keeps parent coverage when a refinement and its balancing splits cannot fit. It prevents the missing regions possible in the legacy depth-first budget path.
- Balanced geometry uses normalized power-of-two density changes compatible with its true stitching ratio. The normalized collapse cap is at least 2; mandatory balancing remains enabled in this mode.
- New CDLOD shader distance calculations include actor/component scale and use the originating camera in shadow snapshots. Morph padding is included in leaf draw culling.
- CDLOD requests shadow-cache invalidation for camera-dependent deformation and retains the existing GPUScene VSM shadow submission path.
- Render-target content updates refresh CDLOD's source collision/readback state without rebuilding its visible grid/proxy. Texture-resource replacements still trigger the existing resource-change rebuild path.
- Component bounds use the absolute displacement intensity, avoiding invalid extents for a negative intensity supplied through C++.
- Current camera-morphed mesh baking is explicitly rejected. Source-heightfield baking is available; the full-patch source bake respects the existing full-plane factor cap. Exact camera-morphed vertex-perfect collision falls back to manual source-heightfield readback.
- The legacy quadtree selector body is unchanged below the new mode-dispatch branch. `DistanceBasedQuadtree` retains numeric value 5; new modes append values 6, 7, and 8.

### Remaining limits

The new modes are experimental scalar-heightfield paths. CDLOD rejects vector displacement, active ocean waves, and normal-map mode. Its geometry-normal choices use heightfield finite differences; they do not reproduce every compute-normal algorithm. It does not add streaming, adaptive multi-heightmap tiles, per-node height-range acceleration, indirect GPU draw selection, Nanite, runtime distance fields, ray tracing, full Lumen, or previous-frame deformation velocity. A restrictive leaf budget can still produce topology pops as detail is reassigned. CPU selection, shadow invalidation cost, interactive fly-through behavior, packaged builds, and other RHIs require further profiling/testing.

### Follow-up: reported sparse single-grid terrain

Investigated the supplied single-grid settings: 256 quads, near distance 200000 cm, ratio 1.5, morph start 0.7, and three morph levels. At the earlier actor scale 4096 and plane size 1000, the unmorphed spacing is 160 m. Three fully completed stages increase it to 1280 m. Close-camera coarseness is therefore possible even before morphing. The limit is 1024 quads per axis, and neither tessellation factor nor quadtree depth increases the single grid's density.

Added `GPURuntimeTessellation.LOD.GPUGridResolution`, checking actual generated buffers at 256/512/1024 quads, plus GPU morph cases reproducing the user's distances and scale. The generated grids have the requested resolution and stride; no hidden 256-quad clamp or loss of resolution in factor conversion was found. The findings document now compares single-grid and adaptive-patch spacing and explains how to isolate base density with zero single-grid morph levels.

Validation uses an isolated project plugin copy at `LocalBuild/GridCheck`, preserving the plugin binary used by the user's open editor. The original 12-test reports above remain intact; density follow-up reports/logs are `GridDensityReportsSM5`, `GridDensityReportsSM6`, `GridDensitySM5.log`, `GridDensitySM6.log`, and `BuildGridDensity.log` in the investigation directory. Runtime rendering behavior is unchanged by this follow-up.

The isolated module build succeeds, and **all 13 tests pass on DX12 SM5 and SM6**, with zero failures or skips. SM5 has no test warnings; one passing SM6 test captured unrelated EOS backend connection warnings. GPU readback confirms 66,049 / 263,169 / 1,050,625 vertices for 256 / 512 / 1024 quads, unchanged near-camera coordinates with the reported settings, and 33 distinct row positions after all three morph levels complete.
