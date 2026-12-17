#pragma once

#include "Core/Common.h"

struct Volume
{
	Shader mNanoVDBVisualizeShader = Shader().FileName("Shader/Features/Volume/NanoVDBVisualize.hpp").CSName("NanoVDBVisualizeCS");

	static NanoVDBInfo LoadNanoVDB(const std::filesystem::path& inPath, ViewDescriptorIndex inBufferSRV, Buffer& buffer);
	void GenerateTexture(ID3D12GraphicsCommandList4* inCommandList, Texture& texture, uint inInstanceIndex);
	void ImGuiShowMenus();
};
