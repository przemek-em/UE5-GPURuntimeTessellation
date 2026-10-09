// Licensed under the MIT License. See LICENSE file in the project root.
#include "GPUCDLODTessellationSceneProxy.h"
#include "GPUTessellationLOD.h"
#include "GPUTessellationRendering.h"
#include "Engine/Engine.h"
#include "Materials/MaterialRenderProxy.h"
#include "TextureResource.h"
#include "RenderUtils.h"

namespace
{
struct FCDLODFrameData : FOneFrameResource
{
	FGPUTessellationCDLODBatchData Data;
};
}

FGPUCDLODTessellationSceneProxy::FGPUCDLODTessellationSceneProxy(const UGPUTessellationComponent* Component)
	: FPrimitiveSceneProxy(Component), Settings(Component->GetEffectiveTessellationSettings())
	, VertexFactory(GetScene().GetFeatureLevel()), ShadowVertexFactory(GetScene().GetFeatureLevel())
	, HeightResource(Component->DisplacementTexture ? Component->DisplacementTexture->GetResource() : nullptr)
	, SubtractResource(Component->SubtractTexture ? Component->SubtractTexture->GetResource() : nullptr)
	, LocalBounds(Component->CalcBounds(FTransform::Identity))
{
	bVFRequiresPrimitiveUniformBuffer = true;
	bSupportsGPUScene = false;
	bAffectDistanceFieldLighting = false;
	// Camera-dependent vertex deformation is invisible to the normal transform-based cache checks.
	ShadowCacheInvalidationBehavior = EShadowCacheInvalidationBehavior::Always;
	bGoodCandidateForCachedShadowmap = false;
	UMaterialInterface* Material = Component->GetMaterial(0);
	if (!Material) { Material = UMaterial::GetDefaultMaterial(MD_Surface); }
	MaterialProxy = Material->GetRenderProxy();
	MaterialRelevance = Material->GetRelevance(GetScene().GetShaderPlatform());
}

void FGPUCDLODTessellationSceneProxy::CreateRenderThreadResources(FRHICommandListBase& RHICmdList)
{
	FGPUTessellationSettings GridSettings;
	GridSettings.LODMode = EGPUTessellationLODMode::Disabled;
	GridSettings.TessellationFactor = GetCDLODGridQuads(Settings) / 4;
	GridSettings.PlaneSizeX = GridSettings.PlaneSizeY = 1;
	GridSettings.DisplacementIntensity = 0;
	GridSettings.bUseSineWaveDisplacement = false;
	GridSettings.NormalCalculationMethod = EGPUTessellationNormalMethod::Disabled;
	FRDGBuilder GraphBuilder(FRHICommandListExecutor::GetImmediateCommandList());
	FGPUTessellationMeshBuilder Builder;
	Builder.ExecuteTessellationPipeline(GraphBuilder, GridSettings, FMatrix::Identity, FVector::ZeroVector,
		nullptr, nullptr, nullptr, Buffers);
	GraphBuilder.Execute();
	if (!Buffers.IsValid()) { return; }
	for (FGPUTessellationVertexFactory* VF : { &VertexFactory, static_cast<FGPUTessellationVertexFactory*>(&ShadowVertexFactory) })
	{
		VF->bUseCDLOD = true;
		VF->SetBuffers(Buffers.PositionSRV, Buffers.NormalSRV, Buffers.UVSRV);
		VF->SetHeightNormalParameters(Settings.NormalCalculationMethod == EGPUTessellationNormalMethod::FromHeightTexture && !Settings.bUseSineWaveDisplacement,
			HeightResource ? HeightResource->TextureRHI : FTextureRHIRef(),
			SubtractResource ? SubtractResource->TextureRHI : FTextureRHIRef(), SubtractResource != nullptr,
			Settings.DisplacementIntensity, Settings.HeightTextureNormalDetailStrength, Settings.HeightTextureNormalTexelStep,
			Settings.PlaneSizeX, Settings.PlaneSizeY);
		VF->InitResource(RHICmdList);
	}
}

FGPUCDLODTessellationSceneProxy::~FGPUCDLODTessellationSceneProxy()
{
	VertexFactory.ReleaseResource();
	ShadowVertexFactory.ReleaseResource();
	Buffers.Reset();
}

void FGPUCDLODTessellationSceneProxy::GetDynamicMeshElements(const TArray<const FSceneView*>& Views,
	const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const
{
	if (!Buffers.IsValid() || !VertexFactory.IsInitialized()) { return; }
	const bool bVSM = UseNonNaniteVirtualShadowMaps(GetScene().GetShaderPlatform(), GetScene().GetFeatureLevel());
	const bool bWireframe = AllowDebugViewmodes() && ViewFamily.EngineShowFlags.Wireframe;
	FMaterialRenderProxy* WireframeProxy = nullptr;
	if (bWireframe)
	{
		auto* Wireframe = new FColoredMaterialRenderProxy(GEngine->WireframeMaterial->GetRenderProxy(), FLinearColor(.2f, .7f, 1));
		Collector.RegisterOneFrameMaterialProxy(Wireframe);
		WireframeProxy = Wireframe;
	}
	const int32 Quads = GetCDLODGridQuads(Settings);
	const FMatrix ComponentMatrix = GetLocalToWorld();
	const FMatrix WorldToLocal = ComponentMatrix.Inverse();
	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		if (!(VisibilityMap & (1u << ViewIndex))) { continue; }
		const FSceneView& View = *Views[ViewIndex];
		const bool bShadowView = View.GetDynamicMeshElementsShadowCullFrustum() != nullptr;
		// Shadow view snapshots retain the source camera's ViewOrigin when overriding the view matrix.
		const FVector Camera = View.ViewMatrices.GetViewOrigin();
		TArray<FGPUTessellationPatchInfo> Leaves;
		if (Settings.LODMode == EGPUTessellationLODMode::CDLODPatches)
		{
			BuildBalancedGPUTessellationLeaves(Settings, ComponentMatrix, Camera, Leaves);
		}
		else
		{
			auto& Leaf = Leaves.AddDefaulted_GetRef();
			Leaf.PatchOffset = FVector2f::ZeroVector;
			Leaf.PatchSize = FVector2f(1, 1);
			Leaf.QuadtreeDepth = 0;
			Leaf.WorldBounds = LocalBounds.GetBox().TransformBy(ComponentMatrix);
		}
		auto& Uniform = Collector.AllocateOneFrameResource<FDynamicPrimitiveUniformBuffer>();
		SetGPUTessellationPrimitiveUniformBuffer(*this, Collector, GetBounds(), LocalBounds, Uniform);
		for (const auto& Leaf : Leaves)
		{
			// A descendant can morph along the root lattice; include that movement in draw culling.
			const FVector LocalPad(Settings.PlaneSizeX / (Quads * FMath::Clamp(Settings.QuadtreeRootTileCountX, 1, 8)),
				Settings.PlaneSizeY / (Quads * FMath::Clamp(Settings.QuadtreeRootTileCountY, 1, 8)), 0);
			const FVector WorldPad = ComponentMatrix.GetScaledAxis(EAxis::X).GetAbs() * LocalPad.X + ComponentMatrix.GetScaledAxis(EAxis::Y).GetAbs() * LocalPad.Y;
			if (Settings.bEnableQuadtreeCulling && !IsGPUTessellationBoxVisible(View, Leaf.WorldBounds.GetCenter(), Leaf.WorldBounds.GetExtent() + WorldPad)) { continue; }
			auto& Frame = Collector.AllocateOneFrameResource<FCDLODFrameData>();
			auto& Data = Frame.Data;
			Data.Patch = FVector4f(Leaf.PatchOffset.X, Leaf.PatchOffset.Y, Leaf.PatchSize.X, Leaf.PatchSize.Y);
			const bool bPatches = Settings.LODMode == EGPUTessellationLODMode::CDLODPatches;
			const int32 Limit = bPatches ? FMath::Clamp(Settings.QuadtreeMaxDepth, 0, 8) : FMath::Clamp(Settings.CDLODSingleGridLevels, 0, FMath::Min(8, int32(FMath::FloorLog2(Quads)) - 1));
			Data.Grid = FVector4f(Quads, bPatches ? Limit - Leaf.QuadtreeDepth : 0, Limit, bPatches ? GetCDLODCoarseEdgeMask(Leaf, Leaves) : 0);
			Data.Distance = FVector4f(FMath::Max(1.f, Settings.CDLODNearDistance), FMath::Clamp(Settings.CDLODDistanceRatio, 1.5f, 4.f),
				FMath::Clamp(Settings.CDLODMorphStartRatio, 0.f, .95f), Settings.DisplacementOffset);
			Data.CameraLocal = FVector3f(FVector(WorldToLocal.TransformPosition(Camera)));
			Data.SurfaceFlags = (Settings.NormalCalculationMethod == EGPUTessellationNormalMethod::Disabled ? 1u : 0u) |
				(Settings.bInvertNormals ? 2u : 0u) | (Settings.bUseSineWaveDisplacement ? 4u : 0u);
			Data.NormalIntensity = Settings.NormalCalculationMethod == EGPUTessellationNormalMethod::FromHeightTexture ? 1.f : Settings.NormalIntensity;
			FMeshBatch& Mesh = Collector.AllocateMesh();
			auto& Element = Mesh.Elements[0];
			Element.UserData = &Data;
			Element.IndexBuffer = &Buffers.IndexBuffer;
			Element.FirstIndex = 0;
			Element.NumPrimitives = Buffers.IndexCount / 3;
			Element.MinVertexIndex = 0;
			Element.MaxVertexIndex = Buffers.VertexCount - 1;
			Element.PrimitiveUniformBufferResource = &Uniform.UniformBuffer;
			Element.PrimitiveIdMode = PrimID_ForceZero;
			Mesh.VertexFactory = &VertexFactory;
			Mesh.bWireframe = bWireframe && !bShadowView;
			Mesh.MaterialRenderProxy = Mesh.bWireframe ? WireframeProxy : MaterialProxy;
			Mesh.ReverseCulling = IsLocalToWorldDeterminantNegative();
			Mesh.Type = PT_TriangleList;
			Mesh.DepthPriorityGroup = SDPG_World;
			Mesh.bCanApplyViewModeOverrides = !bShadowView;
			Mesh.CastShadow = IsShadowCast(&View);
			Collector.AddMesh(ViewIndex, Mesh);
			if (bShadowView && bVSM && ShadowVertexFactory.IsInitialized())
			{
				FMeshBatch& ShadowMesh = Collector.AllocateMesh();
				ShadowMesh = Mesh;
				ShadowMesh.VertexFactory = &ShadowVertexFactory;
				ShadowMesh.bUseForMaterial = ShadowMesh.bUseForDepthPass = ShadowMesh.bUseAsOccluder = false;
				ShadowMesh.Elements[0].PrimitiveIdMode = PrimID_DynamicPrimitiveShaderData;
				Collector.AddMesh(ViewIndex, ShadowMesh);
			}
		}
	}
}

FPrimitiveViewRelevance FGPUCDLODTessellationSceneProxy::GetViewRelevance(const FSceneView* View) const
{
	FPrimitiveViewRelevance Result;
	Result.bDrawRelevance = IsShown(View);
	Result.bShadowRelevance = IsShadowCast(View);
	Result.bDynamicRelevance = true;
	Result.bRenderInMainPass = ShouldRenderInMainPass();
	Result.bRenderInDepthPass = ShouldRenderInDepthPass();
	Result.bRenderCustomDepth = ShouldRenderCustomDepth();
	Result.bUsesLightingChannels = GetLightingChannelMask() != GetDefaultLightingChannelMask();
	Result.bTranslucentSelfShadow = bCastVolumetricTranslucentShadow;
	MaterialRelevance.SetPrimitiveViewRelevance(Result);
	Result.bVelocityRelevance = DrawsVelocity() && Result.bOpaque && Result.bRenderInMainPass;
	return Result;
}

uint32 FGPUCDLODTessellationSceneProxy::GetMemoryFootprint() const { return sizeof(*this) + GetAllocatedSize(); }
SIZE_T FGPUCDLODTessellationSceneProxy::GetTypeHash() const { static size_t Unique; return reinterpret_cast<SIZE_T>(&Unique); }
