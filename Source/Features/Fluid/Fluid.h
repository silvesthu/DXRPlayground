#pragma once

#include "Core/Common.h"

class Fluid
{
public:
	static constexpr uint kSize = 64;
	static constexpr float kTimeStep = 1.0f / 60.0f;
	static_assert(std::has_single_bit(kSize) && kSize % 8 == 0); // Periodic indexing and 8x8 groups

	struct Profile
	{
		bool mEnabled = false;
		bool mPaused = false;
		float mViscosity = 0.001f;
		float mStrength = 1.8f;
		int mPressureIterations = 64;
		int mView = 0;
	};
	Profile mProfile;

	struct Shaders
	{
		Shader mSeed = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("SeedCS");
		Shader mAddSources = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("AddSourcesCS");
		Shader mDiffuse = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("DiffuseCS");
		Shader mDivergence = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("DivergenceCS");
		Shader mPressure = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("PressureCS");
		Shader mProject = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("ProjectCS");
		Shader mAdvectVelocity = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("AdvectVelocityCS");
		Shader mAdvectDye = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("AdvectDyeCS");
		Shader mDisplay = Shader().FileName("Shader/Features/Fluid/Fluid.hpp").CSName("DisplayCS");
	};

	struct Runtime
	{
		Shaders mShaders;
		Texture mVelocity = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidVelocityUAV).SRVIndex(ViewDescriptorIndex::FluidVelocitySRV).Name("Fluid.Velocity");
		Texture mVelocityRHS = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidVelocityRHSUAV).SRVIndex(ViewDescriptorIndex::FluidVelocityRHSSRV).Name("Fluid.VelocityRHS");
		Texture mDye = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidDyeUAV).SRVIndex(ViewDescriptorIndex::FluidDyeSRV).Name("Fluid.Dye");
		Texture mDyeTemp = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidDyeTempUAV).SRVIndex(ViewDescriptorIndex::FluidDyeTempSRV).Name("Fluid.DyeTemp");
		Texture mPressure = Texture().Format(DXGI_FORMAT_R32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidPressureUAV).SRVIndex(ViewDescriptorIndex::FluidPressureSRV).Name("Fluid.Pressure");
		Texture mDivergence = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidDivergenceUAV).SRVIndex(ViewDescriptorIndex::FluidDivergenceSRV).Name("Fluid.Divergence");
		Texture mDisplay = Texture().Format(DXGI_FORMAT_R32G32B32A32_FLOAT).UAVIndex(ViewDescriptorIndex::FluidDisplayUAV).SRVIndex(ViewDescriptorIndex::FluidDisplaySRV).Name("Fluid.Display");

		Buffer mInspect = Buffer().Stride(sizeof(float4)).ElementCount(3).UAVIndex(ViewDescriptorIndex::FluidInspectUAV).Readback(true).Name("Fluid.Inspect");
		int2 mCell = int2(kSize / 2);
		bool mReadbackValid[kFrameInFlightCount] = {};

		std::array<Texture*, 7> Textures()
		{
			return { &mVelocity, &mVelocityRHS, &mDye, &mDyeTemp, &mPressure, &mDivergence, &mDisplay };
		}

		uint mStepCount = 0;
		uint mInstanceID = InvalidInstanceID;
	};
	Runtime mRuntime;

	void OnSceneLoaded();
	void ReloadShaders();
	void Update();
	void Render(ID3D12GraphicsCommandList4* inCommandList);
	void Finalize();
	void ImGuiShowMenus();

	bool ConfigureValidation(std::string_view inInstanceName, uint inSteps);
	bool Ready() const;

private:
	std::string mValidationTarget;
	bool mReloadRequested = true;
	bool mCompileFailed = false;
	bool mResetRequested = true;
	bool mDisplayDirty = true;
	bool mInspectDirty = false;
	uint mPendingSteps = 0;
};
extern Fluid gFluid;
