#pragma once

#include "Common.h"

namespace DefaultRendering
{
	void Render(ID3D12GraphicsCommandList4* command_list, ID3D12Resource* back_buffer, uint32_t back_buffer_index);
}
