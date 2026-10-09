// Licensed under the MIT License. See LICENSE file in the project root.
#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
#include "Misc/AutomationTest.h"
#include "GPUTessellationLOD.h"
#include "GPUTessellationVertexFactory.h"
#include "RenderGraphUtils.h"
#include "RHIGPUReadback.h"
#include "TextureResource.h"
#include "RHIStaticStates.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "PropertyEditorModule.h"
#include "IDetailsView.h"
#include "PropertyPath.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUQuadtreeBudgetTest, "GPURuntimeTessellation.LOD.BalancedCoverage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FGPUQuadtreeBudgetTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Saved legacy enum value"), uint8(EGPUTessellationLODMode::DistanceBasedQuadtree), uint8(5));
	FGPUTessellationSettings Settings;
	Settings.PlaneSizeX = Settings.PlaneSizeY = 1000;
	Settings.DisplacementIntensity = 200;
	Settings.QuadtreeMaxDepth = 5;
	Settings.QuadtreeLevels = { EGPUTessellationPatchLevel::Patch_128, EGPUTessellationPatchLevel::Patch_4 };
	Settings.QuadtreeDistances = { 100, 200 };
	Settings.QuadtreeMaxEdgeCollapseFactor = 3; // Normalize to a real divisor (2).
	FGPUTessellationMeshBuilder Builder;
	for (auto Mode : { EGPUTessellationLODMode::DistanceBasedQuadtreeBalanced, EGPUTessellationLODMode::CDLODPatches })
	{
		Settings.LODMode = Mode;
		for (int32 Roots : { 1, 2, 3 })
		{
			Settings.QuadtreeRootTileCountX = Roots;
			Settings.QuadtreeRootTileCountY = 2;
			for (int32 Budget : { 1, 4, 7, 10, 31, 64, 127 })
			{
				Settings.QuadtreeMaxVisibleLeaves = Budget;
				TArray<FGPUTessellationPatchInfo> Leaves;
				Builder.CalculateQuadtreePatchState(Settings, FMatrix::Identity, FVector(-499, -499, 10), nullptr, Leaves);
				double Area = 0;
				for (const auto& Leaf : Leaves) { Area += Leaf.PatchSize.X * Leaf.PatchSize.Y; }
				TestTrue(TEXT("Complete UV coverage with tight budgets"), FMath::IsNearlyEqual(Area, 1.0, 1.e-5));
				TestTrue(TEXT("Budget respected after reserving every root"), Leaves.Num() <= FMath::Max(Budget, Roots * 2));
				for (int32 A = 0; A < Leaves.Num(); ++A)
				{
					for (int32 B = A + 1; B < Leaves.Num(); ++B)
					{
						const auto& L = Leaves[A]; const auto& R = Leaves[B];
						const FVector2f LM = L.PatchOffset + L.PatchSize, RM = R.PatchOffset + R.PatchSize;
						const float X = FMath::Min(LM.X, RM.X) - FMath::Max(L.PatchOffset.X, R.PatchOffset.X);
						const float Y = FMath::Min(LM.Y, RM.Y) - FMath::Max(L.PatchOffset.Y, R.PatchOffset.Y);
						TestFalse(TEXT("Leaves do not overlap"), X > 1.e-6 && Y > 1.e-6);
						if ((X > 1.e-6 && FMath::IsNearlyZero(Y, 1.e-6f)) || (Y > 1.e-6 && FMath::IsNearlyZero(X, 1.e-6f)))
						{
							TestTrue(TEXT("Every shared edge is balanced"), FMath::Abs(L.QuadtreeDepth - R.QuadtreeDepth) <= 1);
						}
					}
					for (int32 Edge = 0; Edge < 4; ++Edge) { TestTrue(TEXT("Normalized edge collapse cap"), Leaves[A].EdgeCollapseFactors[Edge] <= 2); }
				}
			}
		}
	}
	// A camera at the edge of a large node must refine it despite its distant center.
	Settings.LODMode = EGPUTessellationLODMode::DistanceBasedQuadtreeBalanced;
	Settings.QuadtreeRootTileCountX = Settings.QuadtreeRootTileCountY = 1;
	Settings.QuadtreeMaxVisibleLeaves = 64;
	TArray<FGPUTessellationPatchInfo> Leaves;
	Builder.CalculateQuadtreePatchState(Settings, FMatrix::Identity, FVector(-499, -499, 0), nullptr, Leaves);
	TestTrue(TEXT("Bounds-based selection refines near a node corner"), Leaves.Num() > 1);
	Settings.LODMode = EGPUTessellationLODMode::DistanceBasedQuadtree;
	Settings.QuadtreeMaxVisibleLeaves = 1;
	Builder.CalculateQuadtreePatchState(Settings, FMatrix::Identity, FVector::ZeroVector, nullptr, Leaves);
	TestEqual(TEXT("Legacy one-leaf selection retained"), Leaves.Num(), 1);
	return true;
}

class FGPUCDLODTestCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGPUCDLODTestCS);
	SHADER_USE_PARAMETER_STRUCT(FGPUCDLODTestCS, FGlobalShader);
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(FVector4f, CDLODPatch)
		SHADER_PARAMETER(FVector4f, CDLODGrid)
		SHADER_PARAMETER(FVector4f, CDLODDistance)
		SHADER_PARAMETER(FVector3f, CDLODCameraLocal)
		SHADER_PARAMETER(uint32, CDLODSurfaceFlags)
		SHADER_PARAMETER(float, CDLODNormalIntensity)
		SHADER_PARAMETER(FMatrix44f, TestLocalToWorld)
		SHADER_PARAMETER(uint32, SampleCount)
		SHADER_PARAMETER(float, HeightNormalDisplacementIntensity)
		SHADER_PARAMETER(float, HeightNormalPlaneSizeX)
		SHADER_PARAMETER(float, HeightNormalPlaneSizeY)
		SHADER_PARAMETER(uint32, bHasHeightNormalSubtractTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, HeightNormalTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, HeightNormalSubtractTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, HeightNormalSubtractSampler)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float2>, InputUVs)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, OutputSamples)
	END_SHADER_PARAMETER_STRUCT()
	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5); }
};
IMPLEMENT_GLOBAL_SHADER(FGPUCDLODTestCS, "/Plugin/GPURuntimeTessellation/Private/GPUTessellationCDLODTest.usf", "MainCS", SF_Compute);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUCDLODMorphTest, "GPURuntimeTessellation.LOD.GPUGeomorph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FGPUCDLODMorphTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5) { AddWarning(TEXT("Requires a real SM5+ RHI.")); return true; }
	TStrongObjectPtr<UTexture2D> Height(UTexture2D::CreateTransient(64, 64, PF_R32_FLOAT));
	Height->SRGB = false; Height->NeverStream = true;
	float* Pixels = static_cast<float*>(Height->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE));
	for (int32 Y = 0; Y < 64; ++Y) { for (int32 X = 0; X < 64; ++X) { Pixels[Y * 64 + X] = .25f + .25f * (X + .5f) / 64 + .125f * (Y + .5f) / 64; } }
	Height->GetPlatformData()->Mips[0].BulkData.Unlock(); Height->UpdateResource();
	FlushRenderingCommands();
	TArray<TArray<FVector4f>> Results;
	ENQUEUE_RENDER_COMMAND(TestCDLODMorph)([Resource = Height->GetResource(), &Results](FRHICommandListImmediate& RHICmdList)
	{
		auto Evaluate = [&](FVector4f Patch, FVector4f Grid, FVector3f Camera, FMatrix44f Matrix, TArray<FVector2f> UVs,
			FVector4f Distance = FVector4f(100, 2, .7f, 5), float PlaneSize = 100, float HeightIntensity = 100)
		{
			FRDGBuilder Graph(RHICmdList);
			auto* Params = Graph.AllocParameters<FGPUCDLODTestCS::FParameters>();
			Params->CDLODPatch = Patch; Params->CDLODGrid = Grid; Params->CDLODDistance = Distance;
			Params->CDLODCameraLocal = Camera; Params->CDLODSurfaceFlags = 0; Params->CDLODNormalIntensity = 1;
			Params->TestLocalToWorld = Matrix; Params->SampleCount = UVs.Num();
			Params->HeightNormalDisplacementIntensity = HeightIntensity; Params->HeightNormalPlaneSizeX = Params->HeightNormalPlaneSizeY = PlaneSize;
			Params->bHasHeightNormalSubtractTexture = 0;
			Params->HeightNormalTexture = Graph.RegisterExternalTexture(CreateRenderTarget(Resource->TextureRHI, TEXT("CDLODTest.Height")));
			Params->HeightNormalSubtractTexture = Params->HeightNormalTexture;
			Params->HeightNormalSubtractSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
			Params->InputUVs = Graph.CreateSRV(CreateStructuredBuffer(Graph, TEXT("CDLODTest.Input"), UVs));
			auto Output = Graph.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, UVs.Num() * 3), TEXT("CDLODTest.Output"));
			Params->OutputSamples = Graph.CreateUAV(Output);
			TShaderMapRef<FGPUCDLODTestCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
			FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("CDLODTest.Morph"), Shader, Params, FComputeShaderUtils::GetGroupCount(UVs.Num(), 64));
			FRHIGPUBufferReadback Readback(TEXT("CDLODTest.Readback"));
			AddEnqueueCopyPass(Graph, &Readback, Output, UVs.Num() * 3 * 16);
			Graph.Execute(); RHICmdList.SubmitAndBlockUntilGPUIdle();
			auto& Result = Results.AddDefaulted_GetRef(); Result.SetNumUninitialized(UVs.Num() * 3);
			FMemory::Memcpy(Result.GetData(), Readback.Lock(Result.Num() * 16), Result.Num() * 16); Readback.Unlock();
		};
		const FVector2f UV(.5625f, .5625f);
		const FVector3f P(6.25f, 6.25f, 51.09375f);
		for (float Distance : { 0.f, 85.f, 101.f }) { Evaluate(FVector4f(0, 0, 1, 1), FVector4f(16, 0, 1, 0), P + FVector3f(0, 0, Distance), FMatrix44f::Identity, { UV }); }
		Evaluate(FVector4f(0, 0, 1, 1), FVector4f(16, 0, 1, 0), P + FVector3f(0, 0, 85.f / 4096), FScaleMatrix44f(FVector3f(4096)), { UV });
		// Fine west-half edge, collapsed into the neighboring coarse grid, over multiple morph bands.
		TArray<FVector2f> Fine, Coarse;
		for (int32 Y = 0; Y <= 16; ++Y) { Fine.Add(FVector2f(1, Y / 16.f)); Coarse.Add(FVector2f(0, (Y / 2) / 16.f)); }
		for (float Distance : { 0.f, 150.f, 210.f, 350.f, 500.f })
		{
			Evaluate(FVector4f(0, 0, .5f, .5f), FVector4f(16, 0, 3, 2), FVector3f(0, 0, Distance), FMatrix44f::Identity, Fine);
			Evaluate(FVector4f(.5f, 0, 1, 1), FVector4f(16, 1, 3, 0), FVector3f(0, 0, Distance), FMatrix44f::Identity, Coarse);
		}
		// Reproduce the reported 40.96 km single grid and 2/3/4.5 km morph endpoints.
		const FVector2f DenseUV(129.f / 256, .5f);
		const FVector3f DensePosition((DenseUV.X - .5f) * 1000, 0, (.25f + .25f * DenseUV.X + .125f * DenseUV.Y) * 200);
		const FVector4f UserDistances(200000, 1.5f, .7f, 0);
		Evaluate(FVector4f(0, 0, 1, 1), FVector4f(256, 0, 3, 0), DensePosition + FVector3f(0, 0, 1000.f / 4096),
			FScaleMatrix44f(FVector3f(4096)), { DenseUV }, UserDistances, 1000, 200);
		// A distant complete row should collapse to 33 distinct vertices, including both ends.
		TArray<FVector2f> Row;
		for (int32 X = 0; X <= 256; ++X) { Row.Add(FVector2f(X / 256.f, .5f)); }
		Evaluate(FVector4f(0, 0, 1, 1), FVector4f(256, 0, 3, 0), FVector3f(0, 0, 87.5f + 1000000.f / 4096),
			FScaleMatrix44f(FVector3f(4096)), Row, UserDistances, 1000, 200);
	});
	FlushRenderingCommands();
	if (!TestEqual(TEXT("GPU evaluation cases"), Results.Num(), 16)) { return false; }
	const float ExpectedU[] = { .5625f, .53125f, .5f, .53125f };
	for (int32 Case = 0; Case < 4; ++Case)
	{
		const auto& Data = Results[Case];
		TestTrue(TEXT("Continuous XY morph with world-space distances"), FMath::IsNearlyEqual(Data[1].X, ExpectedU[Case], .0001f));
		const float ExpectedHeight = 30 + 25 * Data[1].X + 12.5f * Data[1].Y;
		TestTrue(TEXT("Height resampled at morphed UV"), FMath::IsNearlyEqual(Data[0].Z, ExpectedHeight, .001f));
		TestTrue(TEXT("Generated normal follows the analytical slope"), FVector3f(Data[2]).Equals(FVector3f(-.25f, -.125f, 1).GetSafeNormal(), .001f));
	}
	for (int32 Case = 4; Case < 14; Case += 2)
	{
		for (int32 Vertex = 0; Vertex <= 16; ++Vertex)
		{
			TestTrue(TEXT("Fine/coarse shared-edge positions agree across morph bands"), Results[Case][Vertex * 3].Equals(Results[Case + 1][Vertex * 3], .001f));
			TestTrue(TEXT("Fine/coarse material UVs agree"), Results[Case][Vertex * 3 + 1].Equals(Results[Case + 1][Vertex * 3 + 1], .0001f));
		}
	}
	TestTrue(TEXT("Reported settings retain the full 256-quad lattice within the near band"),
		FMath::IsNearlyEqual(Results[14][1].X, 129.f / 256, 1.e-6f));
	TSet<int32> FarCoordinates;
	for (int32 X = 0; X <= 256; ++X) { FarCoordinates.Add(FMath::RoundToInt(Results[15][X * 3 + 1].X * 256)); }
	TestEqual(TEXT("Three completed morph stages reduce 256 quads to 32 effective quads"), FarCoordinates.Num(), 33);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUCDLODGridResolutionTest, "GPURuntimeTessellation.LOD.GPUGridResolution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FGPUCDLODGridResolutionTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5) { AddWarning(TEXT("Requires a real SM5+ RHI.")); return true; }
	struct FGridResult { int32 Quads, Resolution, Vertices, Indices; FVector2f First, Next, Last; };
	TArray<FGridResult> Results;
	ENQUEUE_RENDER_COMMAND(TestCDLODGridResolution)([&Results](FRHICommandListImmediate& RHICmdList)
	{
		for (int32 RequestedQuads : { 256, 512, 1024 })
		{
			FGPUTessellationSettings Settings;
			Settings.CDLODGridQuads = RequestedQuads;
			const int32 Quads = GetCDLODGridQuads(Settings);
			Settings.TessellationFactor = Quads / 4;
			Settings.PlaneSizeX = Settings.PlaneSizeY = 1;
			Settings.DisplacementIntensity = 0;
			Settings.bUseSineWaveDisplacement = false;
			Settings.NormalCalculationMethod = EGPUTessellationNormalMethod::Disabled;
			FGPUTessellationMeshBuilder Builder;
			FGPUTessellationBuffers Buffers;
			FRDGBuilder Graph(RHICmdList);
			Builder.ExecuteTessellationPipeline(Graph, Settings, FMatrix::Identity, FVector::ZeroVector, nullptr, nullptr, nullptr, Buffers);
			Graph.Execute();
			if (!Buffers.IsValid()) { continue; }
			FRHIGPUBufferReadback Readback(TEXT("CDLODTest.GridUVs"));
			RHICmdList.Transition(FRHITransitionInfo(Buffers.UVBuffer, ERHIAccess::SRVMask, ERHIAccess::CopySrc));
			const uint32 Bytes = Buffers.VertexCount * sizeof(FVector2f);
			Readback.EnqueueCopy(RHICmdList, Buffers.UVBuffer, Bytes);
			RHICmdList.SubmitAndBlockUntilGPUIdle();
			const auto* UVs = static_cast<const FVector2f*>(Readback.Lock(Bytes));
			Results.Add({ Quads, Buffers.ResolutionX, Buffers.VertexCount, Buffers.IndexCount, UVs[0], UVs[1], UVs[Buffers.VertexCount - 1] });
			Readback.Unlock(); Buffers.Reset();
		}
	});
	FlushRenderingCommands();
	TestEqual(TEXT("Every high-density GPU grid generated"), Results.Num(), 3);
	for (const auto& Grid : Results)
	{
		TestEqual(TEXT("No hidden 256-quad clamp in GPU generation"), Grid.Resolution, Grid.Quads + 1);
		TestEqual(TEXT("GPU vertex count matches requested density"), Grid.Vertices, (Grid.Quads + 1) * (Grid.Quads + 1));
		TestEqual(TEXT("Index count covers all requested quads"), Grid.Indices, Grid.Quads * Grid.Quads * 6);
		TestTrue(TEXT("GPU UV stride matches the finest grid spacing"), Grid.Next.Equals(FVector2f(1.f / Grid.Quads, 0), 1.e-6f));
		TestTrue(TEXT("First and closing grid corners are generated"), Grid.First.Equals(FVector2f::ZeroVector, 1.e-6f) && Grid.Last.Equals(FVector2f(1), 1.e-6f));
		AddInfo(FString::Printf(TEXT("%d quads: %d vertices, unmorphed spacing on 40.96 km terrain = %.0f m"), Grid.Quads, Grid.Vertices, 40960.f / Grid.Quads));
	}
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUTessellationLargeGridDispatchTest, "GPURuntimeTessellation.LOD.LargeGridDispatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FGPUTessellationLargeGridDispatchTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5)
	{
		AddWarning(TEXT("Requires a real SM5+ RHI."));
		return true;
	}
	struct FSample
	{
		FVector3f Position;
		FVector3f Normal;
		FVector2f UV;
		uint32 Indices[6];
	};
	static_assert(sizeof(FSample) == 56);
	struct FResult
	{
		int32 Factor, Resolution, VertexCount, IndexCount;
		FIntVector VertexGroups, IndexGroups;
		TArray<int32> SampleSlots;
		TArray<FSample> Samples;
	};
	TArray<FResult> Results;
	ENQUEUE_RENDER_COMMAND(TestLargeGridDispatch)([&Results](FRHICommandListImmediate& RHICmdList)
	{
		for (int32 Factor : { 256, 512, 1024, 1026 })
		{
			FGPUTessellationSettings Settings;
			Settings.LODMode = EGPUTessellationLODMode::Disabled;
			Settings.TessellationFactor = Factor;
			Settings.PlaneSizeX = 1000;
			Settings.PlaneSizeY = 750;
			Settings.DisplacementIntensity = 37;
			Settings.DisplacementOffset = 3;
			Settings.bUseSineWaveDisplacement = false;
			Settings.NormalCalculationMethod = EGPUTessellationNormalMethod::GeometryBased;
			// Generation initializes up normals; inversion proves the normal pass writes every sample.
			Settings.bInvertNormals = true;
			FGPUTessellationMeshBuilder Builder;
			FGPUTessellationBuffers Buffers;
			FRDGBuilder Graph(RHICmdList);
			Builder.ExecuteTessellationPipeline(Graph, Settings, FMatrix::Identity, FVector::ZeroVector,
				nullptr, nullptr, nullptr, Buffers);
			Graph.Execute();
			if (!Buffers.IsValid()) { continue; }

			FResult Result;
			Result.Factor = Factor;
			Result.Resolution = Buffers.ResolutionX;
			Result.VertexCount = Buffers.VertexCount;
			Result.IndexCount = Buffers.IndexCount;
			Result.VertexGroups = FComputeShaderUtils::GetGroupCountWrapped(Buffers.VertexCount, 64);
			Result.IndexGroups = FComputeShaderUtils::GetGroupCountWrapped(Buffers.IndexCount / 6, 64);
			// Cover group boundaries, wrapped row boundaries, the former X limit, and closing corners.
			for (int32 Slot : { 0, 1, 63, 64, 8191, 8192, 8193, 64 * 65535 - 1, 64 * 65535,
				Buffers.VertexCount - 2, Buffers.VertexCount - 1 })
			{
				if (Slot < Buffers.VertexCount) { Result.SampleSlots.AddUnique(Slot); }
			}
			const uint32 SampleBytes = Result.SampleSlots.Num() * sizeof(FSample);
			const auto Desc = FRHIBufferCreateDesc::Create(TEXT("GPUTessellationTest.DispatchSamples"), SampleBytes, 0, EBufferUsageFlags::Static)
				.SetInitialState(ERHIAccess::CopyDest);
			FBufferRHIRef SampleBuffer = RHICmdList.CreateBuffer(Desc);
			const FRHITransitionInfo Transitions[] = {
				{ Buffers.PositionBuffer, ERHIAccess::SRVMask, ERHIAccess::CopySrc },
				{ Buffers.NormalBuffer, ERHIAccess::SRVMask, ERHIAccess::CopySrc },
				{ Buffers.UVBuffer, ERHIAccess::SRVMask, ERHIAccess::CopySrc },
				{ Buffers.IndexBufferRHI, ERHIAccess::VertexOrIndexBuffer, ERHIAccess::CopySrc }
			};
			RHICmdList.Transition(MakeArrayView(Transitions));
			for (int32 Sample = 0; Sample < Result.SampleSlots.Num(); ++Sample)
			{
				const uint32 Slot = Result.SampleSlots[Sample];
				const uint32 QuadSlot = FMath::Min(Slot, uint32(Buffers.IndexCount / 6 - 1));
				const uint32 Offset = Sample * sizeof(FSample);
				RHICmdList.CopyBufferRegion(SampleBuffer, Offset, Buffers.PositionBuffer, Slot * sizeof(FVector3f), sizeof(FVector3f));
				RHICmdList.CopyBufferRegion(SampleBuffer, Offset + 12, Buffers.NormalBuffer, Slot * sizeof(FVector3f), sizeof(FVector3f));
				RHICmdList.CopyBufferRegion(SampleBuffer, Offset + 24, Buffers.UVBuffer, Slot * sizeof(FVector2f), sizeof(FVector2f));
				RHICmdList.CopyBufferRegion(SampleBuffer, Offset + 32, Buffers.IndexBufferRHI, QuadSlot * 6 * sizeof(uint32), 6 * sizeof(uint32));
			}
			RHICmdList.Transition(FRHITransitionInfo(SampleBuffer, ERHIAccess::CopyDest, ERHIAccess::CopySrc));
			FRHIGPUBufferReadback Readback(TEXT("GPUTessellationTest.LargeGrid"));
			Readback.EnqueueCopy(RHICmdList, SampleBuffer, SampleBytes);
			RHICmdList.SubmitAndBlockUntilGPUIdle();
			Result.Samples.SetNumUninitialized(Result.SampleSlots.Num());
			if (const void* Data = Readback.Lock(SampleBytes))
			{
				FMemory::Memcpy(Result.Samples.GetData(), Data, SampleBytes);
				Readback.Unlock();
			}
			else { Result.Samples.Reset(); }
			Results.Add(MoveTemp(Result));
			Buffers.Reset();
		}
	});
	FlushRenderingCommands();
	TestEqual(TEXT("All fixed-resolution GPU pipelines completed"), Results.Num(), 4);
	for (const auto& Result : Results)
	{
		const int32 Quads = Result.Factor * 4;
		const int32 Resolution = Quads + 1;
		TestEqual(TEXT("Full requested resolution is retained"), Result.Resolution, Resolution);
		TestEqual(TEXT("Full vertex count is retained"), Result.VertexCount, Resolution * Resolution);
		TestEqual(TEXT("Full index count is retained"), Result.IndexCount, Quads * Quads * 6);
		TestEqual(TEXT("All GPU samples read back"), Result.Samples.Num(), Result.SampleSlots.Num());
		for (const FIntVector& Groups : { Result.VertexGroups, Result.IndexGroups })
		{
			TestTrue(TEXT("All dispatch dimensions respect the RHI limit"), Groups.X <= GRHIMaxDispatchThreadGroupsPerDimension.X
				&& Groups.Y <= GRHIMaxDispatchThreadGroupsPerDimension.Y && Groups.Z <= GRHIMaxDispatchThreadGroupsPerDimension.Z);
		}
		for (int32 Sample = 0; Sample < Result.Samples.Num(); ++Sample)
		{
			const int32 Slot = Result.SampleSlots[Sample];
			const auto& Data = Result.Samples[Sample];
			const FVector2f ExpectedUV(float(Slot % Resolution) / Quads, float(Slot / Resolution) / Quads);
			const FVector3f ExpectedPosition((ExpectedUV.X - .5f) * 1000, (ExpectedUV.Y - .5f) * 750, 40);
			TestTrue(TEXT("Vertex generation writes the full linear lattice"), Data.UV.Equals(ExpectedUV, 1.e-6f));
			TestTrue(TEXT("Position and displacement reach wrapped rows and the final vertex"), Data.Position.Equals(ExpectedPosition, .001f));
			TestTrue(TEXT("Normal calculation reaches wrapped rows and the final vertex"), Data.Normal.Equals(FVector3f(0, 0, -1), .001f));
			const uint32 QuadSlot = FMath::Min(Slot, Quads * Quads - 1);
			const uint32 V00 = (QuadSlot / Quads) * Resolution + QuadSlot % Quads;
			const uint32 ExpectedIndices[] = { V00, V00 + uint32(Resolution), V00 + 1,
				V00 + 1, V00 + uint32(Resolution), V00 + uint32(Resolution) + 1 };
			for (int32 Index = 0; Index < 6; ++Index)
			{
				TestEqual(TEXT("Both triangles are generated past the old limit and in the closing quad"), Data.Indices[Index], ExpectedIndices[Index]);
			}
		}
		AddInfo(FString::Printf(TEXT("Factor %d: %d vertices, %d triangles; vertex dispatch %s, index dispatch %s"),
			Result.Factor, Result.VertexCount, Result.IndexCount / 3, *Result.VertexGroups.ToString(), *Result.IndexGroups.ToString()));
	}
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUTessellationFixedGeometryTest, "GPURuntimeTessellation.LOD.FixedGeometryEstimates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FGPUTessellationFixedGeometryTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UGPUTessellationComponent> Component(NewObject<UGPUTessellationComponent>());
	Component->TessellationSettings.LODMode = EGPUTessellationLODMode::Disabled;
	for (const FIntPoint Expected : { FIntPoint(1, 9), FIntPoint(3, 17), FIntPoint(511, 2049), FIntPoint(512, 2049),
		FIntPoint(1024, 4097), FIntPoint(1026, 4105), FIntPoint(1536, 6145) })
	{
		Component->TessellationSettings.TessellationFactor = Expected.X;
		Component->RefreshGeometryEstimates();
		const int64 Quads = int64(Expected.Y - 1) * (Expected.Y - 1);
		TestEqual(TEXT("Query matches aligned grid including closing vertex"), Component->GetTessellationResolution(), FIntPoint(Expected.Y));
		TestEqual(TEXT("Vertex query matches estimate"), int64(Component->GetVertexCount()), Component->ApproximateVertexCount);
		TestEqual(TEXT("Triangle query matches estimate"), int64(Component->GetTriangleCount()), Component->ApproximateTriangleCount);
		TestEqual(TEXT("Estimate includes both triangles of every quad"), Component->ApproximateTriangleCount, Quads * 2);
		TestEqual(TEXT("Estimate includes all boundary vertices"), Component->ApproximateVertexCount, int64(Expected.Y) * Expected.Y);
	}
	Component->TessellationSettings.TessellationFactor = 768;
	Component->TessellationSettings.bSubdivideHardEdges = true;
	Component->TessellationSettings.SubdivisionMultiplier = 2;
	Component->RefreshGeometryEstimates();
	TestEqual(TEXT("Fixed subdivision does not clamp to 1024"), Component->GetTessellationResolution(), FIntPoint(6145));
	Component->TessellationSettings.TessellationFactor = MAX_int32;
	Component->TessellationSettings.SubdivisionMultiplier = 8;
	Component->RefreshGeometryEstimates();
	TestEqual(TEXT("Overflow-sized request saturates without wrapping"), Component->GetEffectiveTessellationSettings().TessellationFactor, MAX_int32);
	TestEqual(TEXT("Invalid grid has no misleading estimate"), Component->ApproximateTriangleCount, int64(0));
	TestEqual(TEXT("Invalid triangle query returns zero"), Component->GetTriangleCount(), 0);
	FIntPoint Resolution;
	TestFalse(TEXT("Impossible grid rejected before allocation"), FGPUTessellationMeshBuilder::TryCalculateGridResolution(MAX_int32, Resolution));
	TestTrue(TEXT("Explicit collision/readback cap remains available"), FGPUTessellationMeshBuilder::TryCalculateGridResolution(1536, Resolution, 4097));
	TestEqual(TEXT("Capped path keeps its former bound"), Resolution, FIntPoint(4097));
	Component->TessellationSettings.LODMode = EGPUTessellationLODMode::Disabled;
	Component->TessellationSettings.bSubdivideHardEdges = false;
	Component->TessellationSettings.TessellationFactor = 3; // Rounded to 16 quads, not 12.
	Component->RefreshGeometryEstimates();
	FProperty* FactorProperty = FGPUTessellationSettings::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGPUTessellationSettings, TessellationFactor));
	if (TestNotNull(TEXT("Factor editor property exists"), FactorProperty))
	{
		TestFalse(TEXT("Factor input has no preset maximum"), FactorProperty->HasMetaData(TEXT("ClampMax")));
	}
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bUpdatesFromSelection = false;
	TSharedRef<IDetailsView> Details = PropertyEditor.CreateDetailView(DetailsArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Field)
	{
		return Field.Property.GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateTriangleCount)
			|| Field.Property.GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateVertexCount)
			|| Field.Property.GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateMeshBufferMiB)
			|| Field.Property.GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, GeometryEstimateStatus);
	}));
	auto CountDisplayedEstimates = [&Details]()
	{
		int32 Count = 0;
		for (const FPropertyPath& Path : Details->GetPropertiesInOrderDisplayed())
		{
			const FProperty* Field = Path.IsValid() ? Path.GetLeafMostProperty().Property.Get() : nullptr;
			if (Field && (Field->GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateTriangleCount)
				|| Field->GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateVertexCount)
				|| Field->GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, ApproximateMeshBufferMiB)
				|| Field->GetFName() == GET_MEMBER_NAME_CHECKED(UGPUTessellationComponent, GeometryEstimateStatus))) { ++Count; }
		}
		return Count;
	};
	Details->SetObject(Component.Get());
	Details->ForceRefresh();
	TestEqual(TEXT("Fixed-resolution estimates appear in actual Details view"), CountDisplayedEstimates(), 4);
	Component->TessellationSettings.LODMode = EGPUTessellationLODMode::CDLODSingleGrid;
	Component->RefreshGeometryEstimates();
	Details->ForceRefresh();
	TestEqual(TEXT("Fixed-only estimates are hidden in CDLOD Details view"), CountDisplayedEstimates(), 0);
	Details->SetObject(nullptr);
	Component->TessellationSettings.LODMode = EGPUTessellationLODMode::Disabled;
	Component->RefreshGeometryEstimates();
	if (GUsingNullRHI) { AddWarning(TEXT("Actual mesh bake requires a real RHI.")); return true; }
	Component->BakeAssetDirectory = TEXT("/Game/GPUTessellationAutomation");
	Component->BakeAssetName = TEXT("FixedGridEstimate_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	Component->bBakeMeshAutoSaveAsset = false;
	Component->bBakeMeshUseComplexCollision = false;
	UStaticMesh* Mesh = Component->BakeCurrentTessellationToStaticMeshAsset();
	if (!TestNotNull(TEXT("Component bake succeeds"), Mesh)) { return false; }
	if (TestNotNull(TEXT("Baked render data exists"), Mesh->GetRenderData()) && Mesh->GetRenderData()->LODResources.Num() > 0)
	{
		TestEqual(TEXT("Actual baked triangle count matches estimate"), int64(Mesh->GetRenderData()->LODResources[0].GetNumTriangles()), Component->ApproximateTriangleCount);
	}
	FAssetRegistryModule::AssetDeleted(Mesh);
	Mesh->ClearFlags(RF_Standalone);
	Mesh->GetPackage()->SetDirtyFlag(false);
	Mesh->MarkAsGarbage();
	return true;
}
#endif
