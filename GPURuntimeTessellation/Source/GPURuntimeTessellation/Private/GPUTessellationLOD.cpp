// Licensed under the MIT License. See LICENSE file in the project root.
#include "GPUTessellationLOD.h"

namespace
{
constexpr float EdgeEpsilon = 1.e-6f;

bool ShareEdge(const FGPUTessellationPatchInfo& A, const FGPUTessellationPatchInfo& B)
{
	const FVector2f AMax = A.PatchOffset + A.PatchSize, BMax = B.PatchOffset + B.PatchSize;
	const float OverlapX = FMath::Min(AMax.X, BMax.X) - FMath::Max(A.PatchOffset.X, B.PatchOffset.X);
	const float OverlapY = FMath::Min(AMax.Y, BMax.Y) - FMath::Max(A.PatchOffset.Y, B.PatchOffset.Y);
	return (OverlapY > EdgeEpsilon && (FMath::IsNearlyEqual(A.PatchOffset.X, BMax.X, EdgeEpsilon) || FMath::IsNearlyEqual(AMax.X, B.PatchOffset.X, EdgeEpsilon))) ||
		(OverlapX > EdgeEpsilon && (FMath::IsNearlyEqual(A.PatchOffset.Y, BMax.Y, EdgeEpsilon) || FMath::IsNearlyEqual(AMax.Y, B.PatchOffset.Y, EdgeEpsilon)));
}
}

void BuildBalancedGPUTessellationLeaves(const FGPUTessellationSettings& Settings, const FMatrix& LocalToWorld,
	const FVector& CameraPosition, TArray<FGPUTessellationPatchInfo>& OutLeaves)
{
	OutLeaves.Reset();
	const int32 RootsX = FMath::Clamp(Settings.QuadtreeRootTileCountX, 1, 8);
	const int32 RootsY = FMath::Clamp(Settings.QuadtreeRootTileCountY, 1, 8);
	const int32 MaxDepth = FMath::Clamp(Settings.QuadtreeMaxDepth, 0, 8);
	// Reserving all roots preserves coverage even if the caller supplies an impossible cap.
	const int32 Budget = FMath::Max(RootsX * RootsY, FMath::Clamp(Settings.QuadtreeMaxVisibleLeaves, 1, 2048));
	const bool bCDLOD = Settings.LODMode == EGPUTessellationLODMode::CDLODPatches;
	const int32 CollapseCap = 1 << FMath::FloorLog2(FMath::Clamp(Settings.QuadtreeMaxEdgeCollapseFactor, 2, 64));
	const int32 Multiplier = Settings.bSubdivideHardEdges ? FMath::RoundUpToPowerOfTwo(FMath::Clamp(Settings.SubdivisionMultiplier, 2, 8)) : 1;
	TArray<int32> Factors;
	for (int32 Index = 0; Index <= MaxDepth; ++Index)
	{
		const int32 Level = Settings.QuadtreeLevels.Num() ? FMath::Clamp(int32(Settings.QuadtreeLevels[FMath::Min(Index, Settings.QuadtreeLevels.Num() - 1)]), 0, 5) : 2;
		int32 Factor = (4 << Level) * Multiplier;
		if (Index > 0) { Factor = FMath::Clamp(Factor, FMath::Max(4, Factors.Last() / (CollapseCap / 2)), Factors.Last()); }
		Factors.Add(Factor);
	}
	const FVector VectorExtent = Settings.bUseVectorDisplacement ? FVector(
		FMath::Abs(Settings.VectorDisplacementScale.X * Settings.VectorDisplacementIntensity) + FMath::Abs(Settings.VectorDisplacementBias.X * Settings.VectorDisplacementIntensity) + FMath::Max(0.0, Settings.VectorDisplacementBoundsPadding.X),
		FMath::Abs(Settings.VectorDisplacementScale.Y * Settings.VectorDisplacementIntensity) + FMath::Abs(Settings.VectorDisplacementBias.Y * Settings.VectorDisplacementIntensity) + FMath::Max(0.0, Settings.VectorDisplacementBoundsPadding.Y),
		FMath::Abs(Settings.VectorDisplacementScale.Z * Settings.VectorDisplacementIntensity) + FMath::Abs(Settings.VectorDisplacementBias.Z * Settings.VectorDisplacementIntensity) + FMath::Max(0.0, Settings.VectorDisplacementBoundsPadding.Z)) : FVector::ZeroVector;
	const bool bScalarHeight = !Settings.bUseVectorDisplacement || Settings.bAddScalarHeightDisplacementToVector;
	const double MinZ = bScalarHeight ? Settings.DisplacementOffset + FMath::Min(0.f, Settings.DisplacementIntensity) : 0;
	const double MaxZ = bScalarHeight ? Settings.DisplacementOffset + FMath::Max(0.f, Settings.DisplacementIntensity) : 0;
	auto MakeLeaf = [&](FVector2f Offset, FVector2f Size, int32 Depth)
	{
		FGPUTessellationPatchInfo Leaf;
		Leaf.PatchOffset = Offset;
		Leaf.PatchSize = Size;
		Leaf.QuadtreeDepth = Depth;
		Leaf.TessellationLevel = bCDLOD ? GetCDLODGridQuads(Settings) / 4 : Factors[MaxDepth - Depth];
		const int32 Segments = Leaf.TessellationLevel * 4;
		Leaf.ResolutionX = Leaf.ResolutionY = Segments + 1;
		const FVector Min((Offset.X - .5) * Settings.PlaneSizeX, (Offset.Y - .5) * Settings.PlaneSizeY, MinZ);
		const FVector Max((Offset.X + Size.X - .5) * Settings.PlaneSizeX, (Offset.Y + Size.Y - .5) * Settings.PlaneSizeY, MaxZ);
		Leaf.WorldBounds = FBox(Min - VectorExtent - FVector(1), Max + VectorExtent + FVector(1)).TransformBy(LocalToWorld);
		Leaf.WorldCenter = Leaf.WorldBounds.GetCenter();
		Leaf.QuadtreeNodeIndex = int32(HashCombine(GetTypeHash(Depth), HashCombine(GetTypeHash(FMath::RoundToInt(Offset.X * RootsX * 256)), GetTypeHash(FMath::RoundToInt(Offset.Y * RootsY * 256)))) & 0x7fffffff);
		Leaf.bVisible = true; // Keep topology for offscreen shadow casters; cull at submission.
		return Leaf;
	};
	for (int32 Y = 0; Y < RootsY; ++Y)
	{
		for (int32 X = 0; X < RootsX; ++X)
		{
			OutLeaves.Add(MakeLeaf(FVector2f(float(X) / RootsX, float(Y) / RootsY), FVector2f(1.f / RootsX, 1.f / RootsY), 0));
		}
	}
	auto WantsSplit = [&](const FGPUTessellationPatchInfo& Leaf)
	{
		if (Leaf.QuadtreeDepth >= MaxDepth) { return false; }
		const double Distance = FMath::Sqrt(Leaf.WorldBounds.ComputeSquaredDistanceToPoint(CameraPosition));
		if (bCDLOD)
		{
			const double Range = FMath::Max(1.f, Settings.CDLODNearDistance) * FMath::Pow(FMath::Clamp(Settings.CDLODDistanceRatio, 1.5f, 4.f), MaxDepth - Leaf.QuadtreeDepth - 1);
			return Distance < Range;
		}
		int32 Bucket = FMath::Max(0, Settings.QuadtreeLevels.Num() - 1);
		for (int32 Index = 0; Index < Settings.QuadtreeDistances.Num(); ++Index)
		{
			if (Distance <= FMath::Max(0.f, Settings.QuadtreeDistances[Index])) { Bucket = FMath::Min(Index, FMath::Max(0, Settings.QuadtreeLevels.Num() - 1)); break; }
		}
		return Leaf.QuadtreeDepth < FMath::Clamp(MaxDepth - Bucket, 0, MaxDepth);
	};
	while (OutLeaves.Num() + 3 <= Budget)
	{
		TArray<int32> Candidates;
		for (int32 Index = 0; Index < OutLeaves.Num(); ++Index) { if (WantsSplit(OutLeaves[Index])) { Candidates.Add(Index); } }
		Candidates.Sort([&](int32 A, int32 B)
		{
			const double DA = OutLeaves[A].WorldBounds.ComputeSquaredDistanceToPoint(CameraPosition), DB = OutLeaves[B].WorldBounds.ComputeSquaredDistanceToPoint(CameraPosition);
			if (DA != DB) { return DA < DB; }
			if (OutLeaves[A].QuadtreeDepth != OutLeaves[B].QuadtreeDepth) { return OutLeaves[A].QuadtreeDepth < OutLeaves[B].QuadtreeDepth; }
			return A < B;
		});
		bool bSplit = false;
		for (int32 Candidate : Candidates)
		{
			TSet<int32> ToSplit;
			ToSplit.Add(Candidate);
			bool bAdded;
			do
			{
				bAdded = false;
				TArray<int32> Existing = ToSplit.Array();
				for (int32 Index : Existing)
				{
					for (int32 Neighbor = 0; Neighbor < OutLeaves.Num(); ++Neighbor)
					{
						if (!ToSplit.Contains(Neighbor) && OutLeaves[Neighbor].QuadtreeDepth < OutLeaves[Index].QuadtreeDepth && ShareEdge(OutLeaves[Index], OutLeaves[Neighbor]))
						{ ToSplit.Add(Neighbor); bAdded = true; }
					}
				}
			} while (bAdded);
			// Commit the refinement and every required balancing split together, or keep all parents.
			if (OutLeaves.Num() + 3 * ToSplit.Num() > Budget) { continue; }
			TArray<int32> Indices = ToSplit.Array();
			Indices.Sort(TGreater<int32>());
			for (int32 Index : Indices)
			{
				const auto Parent = OutLeaves[Index];
				OutLeaves.RemoveAt(Index, 1, EAllowShrinking::No);
				const FVector2f ChildSize = Parent.PatchSize * .5f;
				for (int32 Y = 0; Y < 2; ++Y) { for (int32 X = 0; X < 2; ++X) { OutLeaves.Add(MakeLeaf(Parent.PatchOffset + ChildSize * FVector2f(X, Y), ChildSize, Parent.QuadtreeDepth + 1)); } }
			}
			bSplit = true;
			break;
		}
		if (!bSplit) { break; }
	}
	for (int32 Index = 0; Index < OutLeaves.Num(); ++Index) { OutLeaves[Index].PatchIndexX = Index; OutLeaves[Index].PatchIndexY = OutLeaves[Index].QuadtreeDepth; }
}

uint32 GetCDLODCoarseEdgeMask(const FGPUTessellationPatchInfo& Leaf, const TArray<FGPUTessellationPatchInfo>& Leaves)
{
	uint32 Mask = 0;
	const FVector2f Max = Leaf.PatchOffset + Leaf.PatchSize;
	for (const auto& Neighbor : Leaves)
	{
		if (Neighbor.QuadtreeDepth >= Leaf.QuadtreeDepth || !ShareEdge(Leaf, Neighbor)) { continue; }
		const FVector2f NMax = Neighbor.PatchOffset + Neighbor.PatchSize;
		if (FMath::IsNearlyEqual(Leaf.PatchOffset.X, NMax.X, EdgeEpsilon)) { Mask |= 1; }
		if (FMath::IsNearlyEqual(Max.X, Neighbor.PatchOffset.X, EdgeEpsilon)) { Mask |= 2; }
		if (FMath::IsNearlyEqual(Leaf.PatchOffset.Y, NMax.Y, EdgeEpsilon)) { Mask |= 4; }
		if (FMath::IsNearlyEqual(Max.Y, Neighbor.PatchOffset.Y, EdgeEpsilon)) { Mask |= 8; }
	}
	return Mask;
}
