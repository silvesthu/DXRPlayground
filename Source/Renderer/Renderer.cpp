#include "Renderer.h"

#include <bit>
#include <xmmintrin.h>
#include "Support/GUI/GUI.h"
#include "Features/Atmosphere/Atmosphere.h"
#include "Features/Cloud/Cloud.h"

void Renderer::Initialize()
{
	mCompiler.Initialize();

	mRuntime.mBRDFExplorer.mBRDFSliceTexture.Initialize();
	for (auto&& texture : mRuntime.mTextures)
		texture.Initialize();
	
	for (auto&& buffer : mRuntime.mBuffers)
		buffer.Initialize();

	InitializeShaders();
	InitializeScreenSizeTextures();
}

void Renderer::Finalize()
{
	mRuntime.Reset();
	mCompiler.Finalize();
}

void Renderer::Render(ID3D12GraphicsCommandList4* inCommandList)
{
	if (gConstants.mMitsubaSampling && !mRuntime.mMitsubaRSqrtTable.mResource)
	{
		// Dr.Jit LLVM starts normalization with the host CPU's packed RSQRT estimate.
		// The ten leading mantissa bits and exponent parity select its normal-input bucket.
		auto& table = mRuntime.mMitsubaRSqrtTable;
		table.Initialize();
		auto* estimates = static_cast<uint*>(table.mUploadPointer[0]);
		const uint reciprocal_offset = table.mElementCount / 2;
		for (uint i = 0; i < reciprocal_offset; ++i)
		{
			const uint bits = ((127u + (i >> 10)) << 23) | ((i & 1023u) << 13);
			const float seed = _mm_cvtss_f32(_mm_rsqrt_ps(_mm_set1_ps(std::bit_cast<float>(bits))));
			estimates[i] = std::bit_cast<uint>(seed);

			// Embree's packet intersector refines an AVX reciprocal estimate.
			const uint reciprocal_bits = (127u << 23) | (i << 12);
			const float reciprocal_seed = _mm_cvtss_f32(_mm_rcp_ps(_mm_set1_ps(std::bit_cast<float>(reciprocal_bits))));
			estimates[reciprocal_offset + i] = std::bit_cast<uint>(reciprocal_seed);
		}
		table.UpdateGPU(inCommandList);
	}

	mRuntime.mBRDFExplorer.mBRDFSliceTexture.UpdateGPU(inCommandList);
	for (auto&& texture : mRuntime.mTextures)
		texture.UpdateGPU(inCommandList);

	if (mSpatialCacheResetRequested)
	{
		uint4 clear_value_uint = { 0, 0, 0, 0 };

		gRenderer.Setup(gRenderer.mRuntime.mClearBufferShader, { .mData0 = { mRuntime.mSpatialHashBuffer.mUAVIndex, ClearMode::UInt4, 0, 0 }, .mData1 = clear_value_uint });
		inCommandList->Dispatch(gAlignUpDiv(mRuntime.mSpatialHashBuffer.GetSizeInBytes() / 16 /* UInt4 */, 64u), 1, 1);

		gRenderer.Setup(gRenderer.mRuntime.mClearBufferShader, { .mData0 = { mRuntime.mSpatialDataBuffer.mUAVIndex, ClearMode::UInt4, 0, 0 }, .mData1 = clear_value_uint });
		inCommandList->Dispatch(gAlignUpDiv(mRuntime.mSpatialHashBuffer.GetSizeInBytes() / 16 /* UInt4 */, 64u), 1, 1);

		mSpatialCacheResetRequested = false;
	}
}

void Renderer::ImGuiShowTextures()
{
	ImGui::Textures(mRuntime.mScreenTextures, "Renderer.Screen", ImGuiTreeNodeFlags_DefaultOpen, mRuntime.mReSTIR.mScreenTextures);
	ImGui::Textures({ &mRuntime.mBRDFExplorer.mBRDFSliceTexture, 1 }, "Renderer", ImGuiTreeNodeFlags_DefaultOpen, mRuntime.mTextures);
}

void Renderer::InitializeScreenSizeTextures()
{
	if (!gHeadless)
	{
		DXGI_SWAP_CHAIN_DESC1 swap_chain_desc;
		gSwapChain->GetDesc1(&swap_chain_desc);

		for (int i = 0; i < kFrameInFlightCount; i++)
		{
			gSwapChain->GetBuffer(i, IID_PPV_ARGS(mRuntime.mBackBuffers[i].mResource.GetAddressOf()));
			std::wstring name = gToWString(mRuntime.mBackBuffers[i].mName + gToString(i));
			mRuntime.mBackBuffers[i].mResource->SetName(name.c_str());

			mRuntime.mBackBuffers[i].mWidth = swap_chain_desc.Width;
			mRuntime.mBackBuffers[i].mHeight = swap_chain_desc.Height;
			mRuntime.mBackBuffers[i].mFormat = swap_chain_desc.Format;

			RTVDescriptorIndex index = RTVDescriptorIndex((uint)mRuntime.mBackBuffers[i].mRTVIndex);
			D3D12_CPU_DESCRIPTOR_HANDLE handle = gCPUContext.mRTVDescriptorHeap.GetCPUHandle(index);
			gDevice->CreateRenderTargetView(mRuntime.mBackBuffers[i].mResource.Get(), nullptr, handle);
		}

		mScreenSize.x = swap_chain_desc.Width;
		mScreenSize.y = swap_chain_desc.Height;
	}

	for (auto&& screen_texture : mRuntime.mScreenTextures)
		screen_texture.Width(mScreenSize.x).Height(mScreenSize.y).Initialize();
	for (auto&& screen_texture : mRuntime.mReSTIR.mScreenTextures)
		screen_texture.Width(mScreenSize.x).Height(mScreenSize.y).Initialize();
}

void Renderer::FinalizeScreenSizeTextures()
{
	for (int i = 0; i < kFrameInFlightCount; i++)
		mRuntime.mBackBuffers[i].mResource = nullptr;
}

void Renderer::InitializeShaders()
{
	mCompiler.CompileShader(mRuntime.mRayQueryShader);
	if (mRuntime.mMitsubaRayQueryShader.mData.mPipelineState)
		mCompiler.CompileShader(mRuntime.mMitsubaRayQueryShader);
	mRuntime.mReSTIR.CompileShaders();
	mCompiler.CompileShader(mRuntime.mDepthShader);
	mCompiler.CompileShader(mRuntime.mClearScreenShader);
	mCompiler.CompileShader(mRuntime.mClearDebugShader);
	mCompiler.CompileShader(mRuntime.mClearBufferShader);
	mCompiler.CompileShader(mRuntime.mGenerateTextureShader);
	mCompiler.CompileShader(mRuntime.mBRDFExplorer.mBRDFSliceShader);
	mCompiler.CompileShader(mRuntime.mReadbackShader);
	mCompiler.CompileShader(mRuntime.mVolume.mNanoVDBVisualizeShader);
	mCompiler.CompileShader(mRuntime.mDiffTexture2DShader);
	mCompiler.CompileShader(mRuntime.mDiffTexture3DShader);
	mCompiler.CompileShader(mRuntime.mLineShader);
	mCompiler.CompileShader(mRuntime.mLineHiddenShader);
	mCompiler.CompileShader(mRuntime.mCompositeShader);
	mCompiler.CompileShader(mRuntime.mSlangShader);

	if (gConfigs.mTestHitShader)
	{
		mCompiler.CompileShader(mRuntime.mRayGenerationShader);
		for (auto&& shader : mRuntime.mCollectionShaders)
			mCompiler.CompileShader(shader);
		mRuntime.mLibShader = mCompiler.CombineShader(mRuntime.mRayGenerationShader, mRuntime.mCollectionShaders);
		mRuntime.mLibShaderTable = mCompiler.CreateShaderTable(mRuntime.mLibShader, mRuntime.mRayGenerationShader, mRuntime.mMissShader);
	}

	if (gAtmosphere.mEnabled)
	{
		for (auto&& shaders : gAtmosphere.mRuntime.mShadersSet)
			for (auto&& shader : shaders)
				mCompiler.CompileShader(shader);
	}

	if (gCloud.mEnabled)
	{
		for (auto&& shader : gCloud.mRuntime.mShaders)
			mCompiler.CompileShader(shader);
	}
}

void Renderer::FinalizeShaders()
{
	// No actual cleanup in case rebuild fails
}

Renderer gRenderer;
GPUTiming gGPUTiming;
