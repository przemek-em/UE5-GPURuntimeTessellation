// Licensed under the MIT License. See LICENSE file in the project root.

#pragma once

#include "CoreMinimal.h"
#include "VertexFactory.h"
#include "RenderResource.h"
#include "LocalVertexFactory.h"
#include "RHICommandList.h"

/** Per-draw CDLOD state; owned by the mesh collector, never shared/mutated between views. */
struct FGPUTessellationCDLODBatchData
{
	FVector4f Patch = FVector4f(0, 0, 1, 1);
	FVector4f Grid = FVector4f(64, 0, 0, 0); // quads, first morph level, level limit, coarse edge mask
	FVector4f Distance = FVector4f(2000, 2, .7f, 0); // finest end, range ratio, morph start ratio, height offset
	FVector3f CameraLocal = FVector3f::ZeroVector;
	uint32 SurfaceFlags = 0; // disabled normals, inverted normals, sine height
	float NormalIntensity = 1;
};

/**
 * Vertex Factory for GPU-tessellated geometry
 * Binds GPU buffer SRVs directly without CPU data
 */
class FGPUTessellationVertexFactory : public FVertexFactory
{
	DECLARE_VERTEX_FACTORY_TYPE(FGPUTessellationVertexFactory);

public:
	FGPUTessellationVertexFactory(ERHIFeatureLevel::Type InFeatureLevel);

	/**
	 * Set GPU buffer SRVs
	 */
	void SetBuffers(FShaderResourceViewRHIRef InPositionSRV, FShaderResourceViewRHIRef InNormalSRV, FShaderResourceViewRHIRef InUVSRV, FShaderResourceViewRHIRef InTangentSRV = FShaderResourceViewRHIRef());

	/** Set optional height texture parameters used to override pixel normals from the source height field. */
	void SetHeightNormalParameters(
		bool bInUseHeightTexturePixelNormals,
		FTextureRHIRef InHeightNormalTextureRHI,
		FTextureRHIRef InHeightNormalSubtractTextureRHI,
		bool bInHasHeightNormalSubtractTexture,
		float InHeightNormalDisplacementIntensity,
		float InHeightNormalStrength,
		float InHeightNormalTexelStep,
		float InHeightNormalPlaneSizeX,
		float InHeightNormalPlaneSizeY);

	/**
	 * Init RHI resources
	 */
	virtual void InitRHI(FRHICommandListBase& RHICmdList) override;

	/**
	 * Release RHI resources
	 */
	virtual void ReleaseRHI() override;

	/**
	 * Should we cache vertex factory shader permutations
	 */
	static bool ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters);
	static void GetPSOPrecacheVertexFetchElements(EVertexInputStreamType InputStreamType, FVertexDeclarationElementList& Elements);

	/**
	 * Modify compile environment for this vertex factory
	 */
	static void ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);

	/**
	 * Validate compile-time settings
	 */
	static void ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform, const FShaderParameterMap& ParameterMap, TArray<FString>& OutErrors);

	/** GPU buffer SRVs (public for shader parameter binding) */
	FShaderResourceViewRHIRef PositionSRV;
	FShaderResourceViewRHIRef NormalSRV;
	FShaderResourceViewRHIRef UVSRV;
	FShaderResourceViewRHIRef TangentSRV;

	FTextureRHIRef HeightNormalTextureRHI;
	FTextureRHIRef HeightNormalSubtractTextureRHI;
	bool bUseHeightTexturePixelNormals = false;
	bool bHasHeightNormalSubtractTexture = false;
	float HeightNormalDisplacementIntensity = 1.0f;
	float HeightNormalStrength = 1.0f;
	float HeightNormalTexelStep = 1.0f;
	float HeightNormalPlaneSizeX = 1000.0f;
	float HeightNormalPlaneSizeY = 1000.0f;
	bool bUseCDLOD = false;
};

/** GPUScene-capable variant used only by shadow-depth views that require instance culling. */
class FGPUTessellationGPUSceneVertexFactory : public FGPUTessellationVertexFactory
{
	DECLARE_VERTEX_FACTORY_TYPE(FGPUTessellationGPUSceneVertexFactory);

public:
	FGPUTessellationGPUSceneVertexFactory(ERHIFeatureLevel::Type InFeatureLevel);
	static void GetPSOPrecacheVertexFetchElements(EVertexInputStreamType InputStreamType, FVertexDeclarationElementList& Elements);

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
};
