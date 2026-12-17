
#include "Core/Shared.h"
#include "Core/Binding.h"
#include "Core/Common.h"
#include "Renderer/ClosestHit.h"

[shader("closesthit")]
void ClosestHit001(inout RayPayload ioPayload, in BuiltInTriangleIntersectionAttributes inAttributes)
{
	ioPayload.mData = float4(0, 0, 1, 0);

	ClosestHitOverride(ioPayload, inAttributes);
}

[shader("anyhit")]
void AnyHit001(inout RayPayload ioPayload, in BuiltInTriangleIntersectionAttributes inAttributes)
{
	float3 barycentrics = float3(1.0 - inAttributes.barycentrics.x - inAttributes.barycentrics.y, inAttributes.barycentrics.xy);
	if (all(barycentrics > 0.1))
		IgnoreHit();
}
