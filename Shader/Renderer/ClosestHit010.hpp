
#include "Core/Shared.h"
#include "Core/Binding.h"
#include "Core/Common.h"
#include "Renderer/ClosestHit.h"

[shader("closesthit")]
void ClosestHit010(inout RayPayload ioPayload, in BuiltInTriangleIntersectionAttributes inAttributes)
{
	ioPayload.mData = float4(0, 1, 0, 0);

	ClosestHitOverride(ioPayload, inAttributes);
}