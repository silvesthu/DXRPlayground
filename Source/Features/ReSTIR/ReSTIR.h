#pragma once

#include "Core/Common.h"

struct ReSTIR
{
	Shader	mReservoirInitializeShader	= Shader().FileName("Shader/Renderer/RayQuery.hpp").CSName("ReservoirInitializeCS");
	Shader	mReservoirTemporalShader	= Shader().FileName("Shader/Renderer/RayQuery.hpp").CSName("ReservoirTemporalCS");
	Shader	mReservoirSpatialShader	= Shader().FileName("Shader/Renderer/RayQuery.hpp").CSName("ReservoirSpatialCS");

	std::array<Texture, 3> mScreenTextures =
	{
		Texture().Format(DXGI_FORMAT_R32G32B32A32_UINT).UAVIndex(ViewDescriptorIndex::ScreenReservoirInitializeUAV).SRVIndex(ViewDescriptorIndex::ScreenReservoirInitializeSRV).Name("Renderer.ScreenReservoirInitializeTexture"),
		Texture().Format(DXGI_FORMAT_R32G32B32A32_UINT).UAVIndex(ViewDescriptorIndex::ScreenReservoirTemporalUAV).SRVIndex(ViewDescriptorIndex::ScreenReservoirTemporalSRV).Name("Renderer.ScreenReservoirTemporalTexture"),
		Texture().Format(DXGI_FORMAT_R32G32B32A32_UINT).UAVIndex(ViewDescriptorIndex::ScreenReservoirSpatialUAV).SRVIndex(ViewDescriptorIndex::ScreenReservoirSpatialSRV).Name("Renderer.ScreenReservoirSpatialTexture"),
	};

	void CompileShaders();
	void Render(ID3D12GraphicsCommandList4* command_list);
	void ImGuiShowMenus();
};
