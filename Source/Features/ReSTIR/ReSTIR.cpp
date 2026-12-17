#include "ReSTIR.h"
#include "Renderer/Renderer.h"

void ReSTIR::CompileShaders()
{
	gRenderer.mCompiler.CompileShader(mReservoirInitializeShader);
	gRenderer.mCompiler.CompileShader(mReservoirTemporalShader);
	gRenderer.mCompiler.CompileShader(mReservoirSpatialShader);
}

void ReSTIR::Render(ID3D12GraphicsCommandList4* command_list)
{
	// ReservoirInitialize
	{
		GPU_TIMING_SCOPE("ReservoirInitialize", command_list, &gStats.mGPUTimingMS.mReservoirInitialize);

		gRenderer.Setup(mReservoirInitializeShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// ReservoirTemporal
	{
		GPU_TIMING_SCOPE("ReservoirTemporal", command_list, &gStats.mGPUTimingMS.mReservoirTemporal);

		gRenderer.Setup(mReservoirTemporalShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// ReservoirSpatial
	{
		GPU_TIMING_SCOPE("ReservoirSpatial", command_list, &gStats.mGPUTimingMS.mReservoirSpatial);

		gRenderer.Setup(mReservoirSpatialShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}
}

void ReSTIR::ImGuiShowMenus()
{
	using namespace ImGui;

	Checkbox("ReSTIR", (bool*)&gConstants.mReSTIR.mEnabled);
	SameLine();
	Separator();
	{
		if (SliderInt("Initial Sample Count", reinterpret_cast<int*>(&gConstants.mReSTIR.mInitialSampleCount), 1, 8))
			gRenderer.mFrameResetRequested = true;

		if (SliderInt("Temporal Sample Count", reinterpret_cast<int*>(&gConstants.mReSTIR.mSampleCountTemporal), 0, 1))
			gRenderer.mFrameResetRequested = true;

		if (SliderInt("Spatial Sample Count", reinterpret_cast<int*>(&gConstants.mReSTIR.mSampleCountSpatial), 0, 8))
			gRenderer.mFrameResetRequested = true;
	}
}
