
#include "Core/Shared.h"
#include "Core/Binding.h"
#include "Core/Common.h"

[shader("miss")]
void Miss(inout RayPayload payload)
{
	payload.mData = 0.1;
}
