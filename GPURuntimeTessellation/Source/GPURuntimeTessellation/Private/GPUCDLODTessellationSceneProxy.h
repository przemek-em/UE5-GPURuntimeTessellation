// Licensed under the MIT License. See LICENSE file in the project root.
#pragma once
#include "PrimitiveSceneProxy.h"
#include "GPUTessellationMeshBuilder.h"
#include "GPUTessellationVertexFactory.h"
#include "MaterialShared.h"

class FTextureResource;

/** One shared grid, per-view leaf selection, and vertex-shader height/geomorph evaluation. */
class FGPUCDLODTessellationSceneProxy final : public FPrimitiveSceneProxy
{
public:
	explicit FGPUCDLODTessellationSceneProxy(const UGPUTessellationComponent* Component);
	virtual ~FGPUCDLODTessellationSceneProxy();
	virtual void CreateRenderThreadResources(FRHICommandListBase& RHICmdList) override;
	virtual void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily,
		uint32 VisibilityMap, FMeshElementCollector& Collector) const override;
	virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override;
	virtual uint32 GetMemoryFootprint() const override;
	virtual SIZE_T GetTypeHash() const override;
private:
	FGPUTessellationSettings Settings;
	FGPUTessellationBuffers Buffers;
	FGPUTessellationVertexFactory VertexFactory;
	FGPUTessellationGPUSceneVertexFactory ShadowVertexFactory;
	FTextureResource* HeightResource = nullptr;
	FTextureResource* SubtractResource = nullptr;
	FBoxSphereBounds LocalBounds;
	FMaterialRenderProxy* MaterialProxy = nullptr;
	FMaterialRelevance MaterialRelevance;
};
