#pragma once

#include "Core/Common.h"

namespace DefaultRendering
{
	void Initialize();
	void InitializeFeatures();
	void FinalizeFeatures();
	void Finalize();

	void ReleaseScreenResources();
	void CreateScreenResources();

	void Update();
	void Render(ID3D12GraphicsCommandList4* command_list, ID3D12Resource* back_buffer, uint32_t back_buffer_index);
}
