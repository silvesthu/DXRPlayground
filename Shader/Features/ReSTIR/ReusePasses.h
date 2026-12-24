#pragma once

#include "Core/Binding.h"
#include "Core/Common.h"
#include "Renderer/Context.h"
#include "Support/DebugUtils.h"
#include "Support/ShaderPrint.h"

void TraceRay(inout PixelContext ioPixelContext);

[numthreads(8, 8, 1)]
void ReservoirInitializeCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, ScreenColorUAV);

	InstanceDataCache::Initialize(inGroupIndex);
	GroupMemoryBarrierWithGroupSync();

	uint2 output_dimensions;
	ScreenColorUAV.GetDimensions(output_dimensions.x, output_dimensions.y);

	PixelContext pixel_context					= (PixelContext)0;
	pixel_context.mPixelIndex					= inDispatchThreadID.xyz;
	pixel_context.mPixelTotal					= uint3(output_dimensions.xy, 1);
	pixel_context.mReservoirInitialize			= true;

	Inspect::Initialize(pixel_context);
	ShaderPrint::Initialize(pixel_context);
	TraceRay(pixel_context);
}

[numthreads(8, 8, 1)]
void ReservoirTemporalCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, ScreenColorUAV);

	InstanceDataCache::Initialize(inGroupIndex);
	GroupMemoryBarrierWithGroupSync();

	uint2 output_dimensions;
	ScreenColorUAV.GetDimensions(output_dimensions.x, output_dimensions.y);

	PixelContext pixel_context					= (PixelContext)0;
	pixel_context.mPixelIndex					= inDispatchThreadID.xyz;
	pixel_context.mPixelTotal					= uint3(output_dimensions.xy, 1);
	pixel_context.mReservoirTemporal			= true;

	Inspect::Initialize(pixel_context);
	ShaderPrint::Initialize(pixel_context);
	TraceRay(pixel_context);
}

[numthreads(8, 8, 1)]
void ReservoirSpatialCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, ScreenColorUAV);

	InstanceDataCache::Initialize(inGroupIndex);
	GroupMemoryBarrierWithGroupSync();

	uint2 output_dimensions;
	ScreenColorUAV.GetDimensions(output_dimensions.x, output_dimensions.y);

	PixelContext pixel_context					= (PixelContext)0;
	pixel_context.mPixelIndex					= inDispatchThreadID.xyz;
	pixel_context.mPixelTotal					= uint3(output_dimensions.xy, 1);
	pixel_context.mReservoirSpatial				= true;

	Inspect::Initialize(pixel_context);
	ShaderPrint::Initialize(pixel_context);
	TraceRay(pixel_context);
}
