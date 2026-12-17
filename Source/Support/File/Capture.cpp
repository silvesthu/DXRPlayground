#include "Capture.h"
#include "Renderer/Renderer.h"

#include <shellapi.h>
#include <wincodec.h>

std::filesystem::path gEnsureDumpDirectoryExists()
{
	std::filesystem::path directory = ".\\Dump\\";
	std::filesystem::create_directory(directory);

	return directory;
}

void gOpenDumpDirectoryInExplorer()
{
	std::filesystem::path command = "";
	command += std::filesystem::current_path();
	command += "\\";
	command += gEnsureDumpDirectoryExists();
	ShellExecuteA(nullptr, "explore", command.string().c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
}

void gOpenSceneDirectoryInExplorer(const std::string_view inPath)
{
	std::filesystem::path command = "";
	command += std::filesystem::current_path();
	command += "\\";
	command += inPath;
	ShellExecuteA(nullptr, "explore", command.parent_path().string().c_str(), nullptr, nullptr, SW_SHOWDEFAULT);
}

void gDumpLuminance()
{
	gCPUContext.mDumpTextureProxy.mResource = gRenderer.mRuntime.mScreenColorTexture.mResource;
	gCPUContext.mDumpTextureProxy.mName = "Luminance";
	gCPUContext.mDumpTextureRef = &gCPUContext.mDumpTextureProxy;
}

void gCaptureRequestedTexture()
{
	if (gCPUContext.mDumpTextureRef != nullptr && gCPUContext.mDumpTextureRef->mResource != nullptr)
	{
		CPUTimingScope timing_scope;
		timing_scope.mTraceName = "DumpTexture";

		DirectX::ScratchImage image;
		DirectX::CaptureTexture(gCommandQueue, gCPUContext.mDumpTextureRef->mResource.Get(), false, image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);

		std::filesystem::path path = gEnsureDumpDirectoryExists();
		path += gCPUContext.mDumpTextureRef->mName;
		path += ".dds";
		DirectX::SaveToDDSFile(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DirectX::DDS_FLAGS_NONE, path.c_str());

		gCPUContext.mDumpTextureRef = nullptr;
	}
}

void gCaptureSequenceFrame()
{
	DirectX::ScratchImage image;
	DirectX::CaptureTexture(gCommandQueue, gRenderer.mRuntime.mScreenReadbackTexture.mResource.Get(), false, image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);

	wchar_t filename[256];
	swprintf_s(filename, L"%03u.png", gRenderer.mSequenceFrameRecording);
	DirectX::SaveToWICFile(image.GetImages(), image.GetImageCount(), DirectX::WIC_FLAGS_NONE, GUID_ContainerFormatPng, filename);
}
