#include "Core/Binding.h"
#include "Features/Volume/NanoVDB.h"

[numthreads(8, 8, 1)]
void NanoVDBVisualizeCS(COMPUTE_SHADER_INPUT)
{
	USING_RESOURCE(StructuredBuffer<InstanceData>, RaytraceInstanceDataSRV);

	uint instance_index							= mRootConstants.mData0.x;
	uint uav_index								= mRootConstants.mData0.y;

	InstanceData instance_data					= RaytraceInstanceDataSRV[instance_index];

	RWTexture3D<float> output					= ResourceDescriptorHeap[uav_index];
	if (any(inDispatchThreadID >= instance_data.mMediumNanoVBD.mSize))
		return;

	NanoVDBContext context;
	context.Initialize(instance_data.mMediumNanoVBD);
	float density								= context.SampleCoords(inDispatchThreadID.xyz);
	output[inDispatchThreadID.xyz]				= density;
}
