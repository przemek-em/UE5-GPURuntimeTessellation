# Changelog - 2026-10-06

## Fixed-resolution compute dispatch

Fixed the handled `GroupCount.X` ensure reported at tessellation factor 512 with LOD disabled. The 2049 x 2049 vertex grid required 65,601 groups along X, exceeding DX12's 65,535 limit. Index generation also exceeded the limit; displacement and normal passes used the same invalid shape.

- Wrapped planar vertex, displacement, normal and index compute groups with Unreal's dispatch utility, and paired the shaders with its linear thread-ID unwrapping helper.
- Retained requested grid resolution and corner coverage, including fixed factor 1024. Advanced affected shader revision defines.
- Updated the tiled-component caller of the shared index shader to use the matching group-count convention.
- Added a real GPU regression for factors 256/512/1024, checking positions, displacement, normals and triangle indices around dispatch boundaries and final corners.
- Stabilized the existing CDLOD content-update test's initial texture/transform state before checking proxy retention.

## Fixed-resolution limits and geometry estimates

- Explained why the old error appeared once: Unreal's ordinary `ensure` reports a call site only once during an editor session. Later silence did not validate that dispatch.
- Removed the planar fixed-resolution factor's editor maximum and effective 1024-factor clamp, including uniform subdivision. Other LOD, CDLOD, patch, collision and full-patch bake limits retain their behavior.
- Shared overflow-checked grid sizing between generation, public vertex/triangle queries, editor estimates and fixed-resolution baking. Unrepresentable buffers are rejected explicitly, while representable requests remain subject to available memory.
- Fixed the grid query's missing closing row/column and resulting count error. Fixed-resolution mesh bakes now use the same complete grid as rendering, including factors above 1024.
- Added read-only Approximate Triangle Count, Approximate Vertex Count, Approximate Mesh Buffer MiB and Geometry Estimate Status under GPU Tessellation > Bake. They include subdivision/alignment and update automatically; Refresh Geometry Estimates is also available. These fields describe the fixed-resolution source grid before asset cleanup, with memory estimates excluding baking/scratch/collision allocations.
- Extended real GPU regression to factor 1026, and added aligned/large/invalid-grid query checks, Details-panel visibility checks and a real component mesh bake compared with its estimate.
- Updated cleanbuild.ps1 for PowerShell, a plugin-only build and editor/process/path checks. Intermediate is cleaned; Binaries and its engine-compatible discovery manifest are retained. A missing manifest is created from this engine's BuildId after a successful first build. Use -SkipClean for incremental builds.