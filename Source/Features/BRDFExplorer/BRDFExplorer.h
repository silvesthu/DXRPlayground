#pragma once

#include "Core/Common.h"

struct BRDFExplorer
{
	Shader mBRDFSliceShader = Shader().FileName("Shader/Features/BRDFExplorer/BRDFSlice.hpp").CSName("BRDFSliceCS");
	Texture mBRDFSliceTexture = Texture().Width(512).Height(512).Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::BRDFSliceUAV).SRVIndex(ViewDescriptorIndex::BRDFSliceSRV).Name("Renderer.BRDFSlice");

	void Render(ID3D12GraphicsCommandList4* command_list);
	void ImGuiShowMenus();
};
