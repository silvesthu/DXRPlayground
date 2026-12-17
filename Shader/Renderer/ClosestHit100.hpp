
#include "Core/Shared.h"
#include "Core/Binding.h"
#include "Core/Common.h"
#include "Renderer/ClosestHit.h"

[shader("closesthit")]
void ClosestHit100(inout RayPayload ioPlayload, in BuiltInTriangleIntersectionAttributes inAttributes)
{
	ioPlayload.mData = float4(1, 0, 0, 0);

	ClosestHitOverride(ioPlayload, inAttributes);
}