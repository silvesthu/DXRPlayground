#include "Core/Binding.h"
#include "Features/BRDFExplorer/BRDFExplorer.h"

[numthreads(8, 8, 1)]
void BRDFSliceCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(RWTexture2D<float4>, BRDFSliceUAV);

	uint2 dimensions;
	BRDFSliceUAV.GetDimensions(dimensions.x, dimensions.y);

	float2 texCoord = (inDispatchThreadID.xy + 0.5) / dimensions;	// [0, 1]
	texCoord.y = 1.0 - texCoord.y;									// match GLSL
	texCoord *= (MATH_PI / 2.0);									// thetaH, thetaD
	float4 fragColor = 0;
	BRDFExplorer::BRDFSlice(texCoord, fragColor);

	BRDFSliceUAV[inDispatchThreadID.xy] = fragColor;
}
