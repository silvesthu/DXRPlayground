#pragma once

#include "Core/Binding.h"

bool IsFluidSurface(uint instanceID)
{
	return mConstants.mFluidInstanceID != InvalidInstanceID && instanceID == mConstants.mFluidInstanceID;
}

// The existing BSDF, visibility and lighting still apply to the selected mesh.
float3 FluidAlbedo(float2 uv)
{
	USING_RESOURCE(Texture2D<float4>, FluidDisplaySRV);
	USING_SAMPLER(SamplerState, BilinearWrap);
	return FluidDisplaySRV.SampleLevel(BilinearWrap, uv, 0).rgb;
}
