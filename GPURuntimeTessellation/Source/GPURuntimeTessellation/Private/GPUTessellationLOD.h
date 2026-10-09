// Licensed under the MIT License. See LICENSE file in the project root.
#pragma once
#include "GPUTessellationMeshBuilder.h"

inline bool IsCDLODTessellationMode(EGPUTessellationLODMode Mode)
{
	return Mode == EGPUTessellationLODMode::CDLODPatches || Mode == EGPUTessellationLODMode::CDLODSingleGrid;
}

inline bool IsQuadtreeTessellationMode(EGPUTessellationLODMode Mode)
{
	return Mode == EGPUTessellationLODMode::DistanceBasedQuadtree ||
		Mode == EGPUTessellationLODMode::DistanceBasedQuadtreeBalanced || Mode == EGPUTessellationLODMode::CDLODPatches;
}

inline int32 GetCDLODGridQuads(const FGPUTessellationSettings& Settings)
{
	return FMath::RoundUpToPowerOfTwo(FMath::Clamp(Settings.CDLODGridQuads, 8, 1024));
}

void BuildBalancedGPUTessellationLeaves(const FGPUTessellationSettings& Settings, const FMatrix& LocalToWorld,
	const FVector& CameraPosition, TArray<FGPUTessellationPatchInfo>& OutLeaves);

// W/E/S/N bits indicate a coarser neighbor. Used only by CDLOD's vertex morph.
uint32 GetCDLODCoarseEdgeMask(const FGPUTessellationPatchInfo& Leaf, const TArray<FGPUTessellationPatchInfo>& Leaves);
