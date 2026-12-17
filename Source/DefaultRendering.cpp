#include "DefaultRendering.h"
#include "Renderer.h"
#include "Scene.h"
#include "Atmosphere.h"
#include "Cloud.h"

void DefaultRendering::Render(ID3D12GraphicsCommandList4* command_list, ID3D12Resource* back_buffer, uint32_t back_buffer_index)
{
	// Update and Upload Constants
	{
		GPU_TIMING_SCOPE("Upload", command_list, &gStats.mGPUTimingMS.mUpload);

		// Update
		{
			// https://google.github.io/filament/Filament.html#imagingpipeline/physicallybasedcamera/exposurevalue
			gConstants.mEV100			= glm::log2(
											(gCameraSettings.mExposureControl.mAperture * gCameraSettings.mExposureControl.mAperture) /
											(1.0f / gCameraSettings.mExposureControl.mInvShutterSpeed) * 100.0f / gCameraSettings.mExposureControl.mSensitivity);
			gConstants.mSunDirection	= glm::vec4(0,1,0,0) * glm::rotate(gConstants.mSunZenith, glm::vec3(0, 0, 1)) * glm::rotate(gConstants.mSunAzimuth + glm::pi<float>() / 2.0f, glm::vec3(0, 1, 0));
			gConstants.mLightCount		= (glm::uint)gScene.GetSceneContent().mLights.size();

			if (!gHeadless && ImGui::IsMouseDown(ImGuiMouseButton_Middle))
				gConstants.mPixelDebugCoord = glm::uvec2(static_cast<uint32_t>(ImGui::GetMousePos().x), (uint32_t)ImGui::GetMousePos().y);
		}

		// Upload
		{
			static Constants sConstantsCopy			= gConstants;

			if (sConstantsCopy.mPixelDebugCoord != gConstants.mPixelDebugCoord)
				gConstants.mDebugFlag |= DebugFlag::UpdateInspectRay;

			// Whitelist to ignore for accumulation reset
			sConstantsCopy.mFrameIndex				= gConstants.mFrameIndex;
			sConstantsCopy.mTime					= gConstants.mTime;
			sConstantsCopy.mCurrentFrameIndex		= gConstants.mCurrentFrameIndex;
			sConstantsCopy.mCurrentFrameWeight		= gConstants.mCurrentFrameWeight;
			sConstantsCopy.mPixelDebugCoord			= gConstants.mPixelDebugCoord;
			sConstantsCopy.mInspectMode				= gConstants.mInspectMode;
			sConstantsCopy.mDebugFlag				= gConstants.mDebugFlag;
			sConstantsCopy.mSpatialCache			= gConstants.mSpatialCache;

			if (memcmp(&sConstantsCopy, &gConstants, sizeof(Constants)) != 0)
				gRenderer.mFrameResetRequested = true;

			{
				if (gRenderer.mFrameResetRequested)
					gConstants.mCurrentFrameIndex = 0;

				int accumulation_frame_count = gRenderer.mFrameUnlimited ? INT_MAX : gRenderer.mFrameCount;
				bool accumulation_done = gConstants.mCurrentFrameIndex + 1 > accumulation_frame_count;
				gConstants.mCurrentFrameIndex = gMin(gConstants.mCurrentFrameIndex, accumulation_frame_count - 1);

				if (accumulation_done || gRenderer.mFramePaused)
					gConstants.mCurrentFrameWeight = 0.0f;
				else
					gConstants.mCurrentFrameWeight = 1.0f / (gConstants.mCurrentFrameIndex + 1);
			}

			sConstantsCopy = gConstants;
			gRenderer.mFrameResetRequested = false;

			memcpy(gRenderer.mRuntime.mConstantsBuffer.mUploadPointer[gGetFrameContextIndex()], &gConstants, sizeof(gConstants));
		}

		// Reset
		{
			gConstants.mDebugFlag &= ~DebugFlag::UpdateInspectRay;

			if (gRenderer.mSpatialCacheActiveOnce)
			{
				gConstants.mSpatialCache.mFrameActive = false;
				gRenderer.mSpatialCacheActiveOnce = false;
			}
		}

		gBarrierTransition(gCommandList, gRenderer.mRuntime.mConstantsBuffer.mResource.Get(), D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_COPY_DEST);
		gCommandList->CopyResource(gRenderer.mRuntime.mConstantsBuffer.mResource.Get(), gRenderer.mRuntime.mConstantsBuffer.mUploadResource[gGetFrameContextIndex()].Get());
		gBarrierTransition(gCommandList, gRenderer.mRuntime.mConstantsBuffer.mResource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
	}

	// Renderer
	{
		GPU_TIMING_SCOPE("Renderer", command_list, &gStats.mGPUTimingMS.mRenderer);

		gRenderer.Render(command_list);
	}

	// Scene
	{
		GPU_TIMING_SCOPE("Scene", command_list, &gStats.mGPUTimingMS.mScene);

		gScene.Render(command_list);
	}

	// Atmosphere
	{
		GPU_TIMING_SCOPE("Atmosphere", command_list, &gStats.mGPUTimingMS.mAtmosphere);

		gAtmosphere.Render(command_list);
	}

	// Cloud
	{
		GPU_TIMING_SCOPE("Cloud", command_list, &gStats.mGPUTimingMS.mCloud);

		gCloud.Render(command_list);
	}

	// Texture Generator
	{
		GPU_TIMING_SCOPE("TextureGenerator", command_list, &gStats.mGPUTimingMS.mTextureGenerator);

		gRenderer.Setup(gRenderer.mRuntime.mGenerateTextureShader);

		BarrierScope scope(command_list, gRenderer.mRuntime.mGenerateTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mRuntime.mGenerateTexture.mWidth, 8u), gAlignUpDiv(gRenderer.mRuntime.mGenerateTexture.mHeight, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// BRDF Slice
	if (!gHeadless)
	{
		GPU_TIMING_SCOPE("BRDFSlice", command_list, &gStats.mGPUTimingMS.mBRDFSlice);

		gRenderer.Setup(gRenderer.mRuntime.mBRDFSliceShader);

		BarrierScope scope(command_list, gRenderer.mRuntime.mBRDFSliceTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mRuntime.mBRDFSliceTexture.mWidth, 8u), gAlignUpDiv(gRenderer.mRuntime.mBRDFSliceTexture.mHeight, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// Clear
	if (!gHeadless)
	{
		GPU_TIMING_SCOPE("Clear", command_list, &gStats.mGPUTimingMS.mClear);

		gRenderer.Setup(gRenderer.mRuntime.mClearScreenShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gRenderer.Setup(gRenderer.mRuntime.mClearDebugShader);
		command_list->Dispatch(gAlignUpDiv(InspectData::kPathLength, 64u), 1, 1);

		BarrierScope depth_scope(command_list, gRenderer.mRuntime.mScreenDebugTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		gRenderer.ClearUnorderedAccessViewFloat(gRenderer.mRuntime.mScreenDebugTexture);

		gBarrierUAV(command_list, nullptr);
	}

	// Depth
	if (!gHeadless)
	{
		GPU_TIMING_SCOPE("Depths", command_list, &gStats.mGPUTimingMS.mDepths);

		BarrierScope depth_scope(command_list, gRenderer.mRuntime.mScreenDepthTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE);

		D3D12_VIEWPORT viewport =
		{
			.TopLeftX = 0.0f,
			.TopLeftY = 0.0f,
			.Width = static_cast<float>(gRenderer.mScreenSize.x),
			.Height = static_cast<float>(gRenderer.mScreenSize.y),
			.MinDepth = 0.0f,
			.MaxDepth = 1.0f,
		};
		command_list->RSSetViewports(1, &viewport);
		D3D12_RECT rect =
		{
			.left = 0,
			.top = 0,
			.right = static_cast<LONG>(gRenderer.mScreenSize.x),
			.bottom = static_cast<LONG>(gRenderer.mScreenSize.y),
		};
		command_list->RSSetScissorRects(1, &rect);
		D3D12_CPU_DESCRIPTOR_HANDLE depth_cpu_handle = gCPUContext.mDSVDescriptorHeap.GetCPUHandle(gRenderer.mRuntime.mScreenDepthTexture.mDSVIndex);
		command_list->OMSetRenderTargets(0, nullptr, false, &depth_cpu_handle);
		command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		gRenderer.Setup(gRenderer.mRuntime.mDepthShader);
		command_list->DrawInstanced(3, 1, 0, 0);

		gBarrierUAV(command_list, nullptr);
	}

	// ReservoirInitialize
	{
		GPU_TIMING_SCOPE("ReservoirInitialize", command_list, &gStats.mGPUTimingMS.mReservoirInitialize);

		gRenderer.Setup(gRenderer.mRuntime.mReservoirInitializeShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// ReservoirTemporal
	{
		GPU_TIMING_SCOPE("ReservoirTemporal", command_list, &gStats.mGPUTimingMS.mReservoirTemporal);

		gRenderer.Setup(gRenderer.mRuntime.mReservoirTemporalShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// ReservoirSpatial
	{
		GPU_TIMING_SCOPE("ReservoirSpatial", command_list, &gStats.mGPUTimingMS.mReservoirSpatial);

		gRenderer.Setup(gRenderer.mRuntime.mReservoirSpatialShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// RayQuery
	{
		GPU_TIMING_SCOPE("RayQuery", command_list, &gStats.mGPUTimingMS.mRayQuery);

		gRenderer.Setup(gRenderer.mRuntime.mRayQueryShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// Test Hit Shader
	if (gConfigs.mTestHitShader)
	{
		GPU_TIMING_SCOPE("HitShader", command_list, &gStats.mGPUTimingMS.mHitShader);

		D3D12_DISPATCH_RAYS_DESC dispatch_rays_desc = {};
		{
			dispatch_rays_desc.Width = gRenderer.mScreenSize.x;
			dispatch_rays_desc.Height = gRenderer.mScreenSize.y;
			dispatch_rays_desc.Depth = 1;

			// RayGen
			dispatch_rays_desc.RayGenerationShaderRecord.StartAddress = gRenderer.mRuntime.mLibShaderTable.mResource->GetGPUVirtualAddress() + gRenderer.mRuntime.mLibShaderTable.mEntrySize * gRenderer.mRuntime.mLibShaderTable.mRayGenOffset;
			dispatch_rays_desc.RayGenerationShaderRecord.SizeInBytes = gRenderer.mRuntime.mLibShaderTable.mEntrySize;

			// Miss
			dispatch_rays_desc.MissShaderTable.StartAddress = gRenderer.mRuntime.mLibShaderTable.mResource->GetGPUVirtualAddress() + gRenderer.mRuntime.mLibShaderTable.mEntrySize * gRenderer.mRuntime.mLibShaderTable.mMissOffset;
			dispatch_rays_desc.MissShaderTable.StrideInBytes = gRenderer.mRuntime.mLibShaderTable.mEntrySize;
			dispatch_rays_desc.MissShaderTable.SizeInBytes = gRenderer.mRuntime.mLibShaderTable.mEntrySize * gRenderer.mRuntime.mLibShaderTable.mMissCount;

			// HitGroup
			dispatch_rays_desc.HitGroupTable.StartAddress = gRenderer.mRuntime.mLibShaderTable.mResource->GetGPUVirtualAddress() + gRenderer.mRuntime.mLibShaderTable.mEntrySize * gRenderer.mRuntime.mLibShaderTable.mHitGroupOffset;
			dispatch_rays_desc.HitGroupTable.StrideInBytes = gRenderer.mRuntime.mLibShaderTable.mEntrySize;
			dispatch_rays_desc.HitGroupTable.SizeInBytes = gRenderer.mRuntime.mLibShaderTable.mEntrySize * gRenderer.mRuntime.mLibShaderTable.mHitGroupCount;
		}

		gRenderer.Setup(gRenderer.mRuntime.mLibShader);
		command_list->DispatchRays(&dispatch_rays_desc);

		gBarrierUAV(command_list, nullptr);
	}

	if (gConfigs.mTestSlangShader)
	{
		GPU_TIMING_SCOPE("Slang", command_list, &gStats.mGPUTimingMS.mSlangShader);

		gRenderer.Setup(gRenderer.mRuntime.mSlangShader);
		command_list->Dispatch(gAlignUpDiv(gRenderer.mScreenSize.x, 8u), gAlignUpDiv(gRenderer.mScreenSize.y, 8u), 1);

		gBarrierUAV(command_list, nullptr);
	}

	// Composite
	if (!gHeadless)
	{
		GPU_TIMING_SCOPE("Composite", command_list, &gStats.mGPUTimingMS.mComposite);

		gBarrierTransition(gCommandList, back_buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
		BarrierScope depth_scope(gCommandList, gRenderer.mRuntime.mScreenDepthTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_READ);

		D3D12_VIEWPORT viewport =
		{
			.TopLeftX = 0.0f,
			.TopLeftY = 0.0f,
			.Width = static_cast<float>(gRenderer.mScreenSize.x),
			.Height = static_cast<float>(gRenderer.mScreenSize.y),
			.MinDepth = 0.0f,
			.MaxDepth = 1.0f,
		};
		gCommandList->RSSetViewports(1, &viewport);
		D3D12_RECT rect =
		{
			.left = 0,
			.top = 0,
			.right = static_cast<LONG>(gRenderer.mScreenSize.x),
			.bottom = static_cast<LONG>(gRenderer.mScreenSize.y),
		};
		gCommandList->RSSetScissorRects(1, &rect);
		D3D12_CPU_DESCRIPTOR_HANDLE back_buffer_cpu_handle = gCPUContext.mRTVDescriptorHeap.GetCPUHandle(gRenderer.mRuntime.mBackBuffers[back_buffer_index].mRTVIndex);
		D3D12_CPU_DESCRIPTOR_HANDLE depth_cpu_handle = gCPUContext.mDSVDescriptorHeap.GetCPUHandle(gRenderer.mRuntime.mScreenDepthTexture.mDSVIndex);
		gCommandList->OMSetRenderTargets(1, &back_buffer_cpu_handle, false, &depth_cpu_handle);

		gCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		gRenderer.Setup(gRenderer.mRuntime.mCompositeShader);
		gCommandList->DrawInstanced(3, 1, 0, 0);

		// Line
		gCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
		gRenderer.Setup(gRenderer.mRuntime.mLineShader);
		gCommandList->DrawInstanced(InspectData::kPathLength * 3 /* Position, Normal, LightPosition */ * 2 /* 2 vertex per line */, 1, 0, 0);

		// Line Hidden
		gCommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
		gRenderer.Setup(gRenderer.mRuntime.mLineHiddenShader);
		gCommandList->DrawInstanced(InspectData::kPathLength * 3 /* Position, Normal, LightPosition */ * 2 /* 2 vertex per line */, 1, 0, 0);
	}
}
