#include "Volume.h"
#include "Renderer/Renderer.h"

#pragma warning(disable: 4244) // possible loss of data
#pragma warning(disable: 4324) // structure was padded due to alignment specifier
#include "Thirdparty/openvdb/nanovdb/NanoVDB.h"
#pragma warning(default: 4244)
#pragma warning(default: 4324)

NanoVDBInfo Volume::LoadNanoVDB(const std::filesystem::path& inPath, ViewDescriptorIndex inBufferSRV, Buffer& buffer)
{
	// Read .nvdb
	std::ifstream file(inPath, std::ios::in | std::ios::binary | std::ios::ate);
	gVerify(file.is_open());

	std::streamsize file_size = file.tellg();
	file.seekg(0, std::ios::beg);

	std::vector<char> file_bytes;
	file_bytes.resize(file_size);
	gVerify(file.read(file_bytes.data(), file_size));

	// Parse .nvdb with minimum dependency on nanovdb library, i.e. NanoVDB.h and its mandatory dependencies
	// Formal implementation see https://github.com/AcademySoftwareFoundation/openvdb/blob/master/nanovdb/nanovdb/io/IO.h
	// In short, .nvdb can have M Segments (Files), each Segment has 1 FileHeader and N (FileMetaData + gridName + GridData with size of FileMetaData::gridSize)
	// Or can be raw grids, not supported here
	nanovdb::io::FileHeader* header = (nanovdb::io::FileHeader*)file_bytes.data();
	gVerify(header->isValid());
	gVerify(header->gridCount > 0);

	nanovdb::io::FileMetaData* meta_data = (nanovdb::io::FileMetaData*)(header + 1);
	gVerify(meta_data->gridSize > 0 && meta_data->gridType == nanovdb::GridType::Float);

	char* grid_name = (char*)(meta_data + 1);

	// nanovdb::NanoGrid<float>, nanovdb::GridData, nanovdb::GridMetaData are all views of grid (same address)
	nanovdb::NanoGrid<float>* grid = (nanovdb::NanoGrid<float>*)(grid_name + meta_data->nameSize);
	gVerify(grid->isValid());

	float grid_min = 0;
	float grid_max = 0;
	grid->tree().extrema(grid_min, grid_max);

	// Upload
	buffer = buffer.
		Stride(sizeof(uint)).
		ElementCount((uint)meta_data->gridSize).
		SRVIndex(inBufferSRV).
		GPU(true).
		UploadOnce(true).
		Name(inPath.filename().string());
	buffer.Initialize();
	gAssert(buffer.mUploadPointer[0] != nullptr);
	memcpy(buffer.mUploadPointer[0], grid, meta_data->gridSize);
	buffer.mUploadResource[0]->Unmap(0, nullptr);
	buffer.mUploadPointer[0] = nullptr;

	auto offset = meta_data->indexBBox.min();
	auto dim = meta_data->indexBBox.dim();

	return
	{
		.mBufferIndex = (uint)buffer.mSRVIndex,
		.mOffset = uint3(offset.x(), offset.y(), offset.z()),
		.mMinimum = grid_min,
		.mSize = uint3(dim.x(), dim.y(), dim.z()),
		.mMaximum = grid_max,
	};
}

void Volume::GenerateTexture(ID3D12GraphicsCommandList4* inCommandList, Texture& texture, uint inInstanceIndex)
{
	BarrierScope scope(inCommandList, texture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	gRenderer.Setup(mNanoVDBVisualizeShader, { .mData0 = { inInstanceIndex, texture.mUAVIndex, 0, 0 } });
	inCommandList->Dispatch(gAlignUpDiv(texture.mWidth, 8u), gAlignUpDiv(texture.mHeight, 8u), texture.mDepth);
}

void Volume::ImGuiShowMenus()
{
	using namespace ImGui;

	if (Checkbox("NanoVDB Generate Texture (in Scene Textures)", &gConfigs.mNanoVDBGenerateTexture))
		gRenderer.mReloadScene = true;

	if (Checkbox("NanoVDB Use Texture (Require Generate)", &gConfigs.mNanoVDBUseTexture))
		gRenderer.mReloadShader = true;
}
