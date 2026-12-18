#include "Fluid.h"
#include "Renderer/Renderer.h"
#include "Scene/Scene.h"
#include "Support/GUI/GUI.h"

Fluid gFluid;

static bool sSupportsFluid(int index)
{
	if (index < 0 || index >= gScene.GetInstanceCount() || index == InvalidInstanceID)
		return false;
	const auto& instance = gScene.GetInstanceData(index);
	if (instance.mBSDF != BSDF::Diffuse || gMaxComponent(instance.mEmission) > 0)
		return false;

	// Material-less OBJ primitives still upload UVs even when mFlags.mUV is
	// unset. Require at least one triangle with a nonzero UV area.
	const auto& scene = gScene.GetSceneContent();
	for (uint i = 0; i + 2 < instance.mIndexCount; i += 3)
	{
		auto uv = [&](uint offset) { return scene.mUVs[instance.mVertexOffset + scene.mIndices[instance.mIndexOffset + i + offset]]; };
		float2 a = uv(1) - uv(0);
		float2 b = uv(2) - uv(0);
		if (a.x * b.y != a.y * b.x)
			return true;
	}
	return false;
}

// Prefer a camera-facing rectangle such as the back wall in CornellBox.
static uint sDefaultSurface()
{
	uint target = InvalidInstanceID;
	float best = -1;
	for (int i = 0; i < gScene.GetInstanceCount(); ++i)
	{
		if (!sSupportsFluid(i))
			continue;
		const auto& instance = gScene.GetInstanceData(i);
		if (target == InvalidInstanceID)
			target = i;
		if (instance.mIndexCount != 6)
			continue;

		float3 normal = glm::normalize(float3(instance.mInverseTranspose[2]));
		float facing = glm::abs(glm::dot(normal, float3(gConstants.CameraFront())));
		if (facing > best)
		{
			best = facing;
			target = i;
		}
	}
	return target;
}

static uint sFindSurface(std::string_view name)
{
	for (int i = 0; i < gScene.GetInstanceCount(); ++i)
		if (gScene.GetInstanceInfo(i).mName == name && sSupportsFluid(i))
			return i;
	return InvalidInstanceID;
}

void Fluid::OnSceneLoaded()
{
	// A validation preset may reload on its first frame. Resolve the name
	// against the new scene before consuming its queued steps.
	mRuntime.mInstanceID = mValidationTarget.empty() ? InvalidInstanceID : sFindSurface(mValidationTarget);
	std::fill_n(mRuntime.mReadbackValid, kFrameInFlightCount, false);
	if (mValidationTarget.empty())
		mPendingSteps = 0;
	mResetRequested = true;
}

bool Fluid::ConfigureValidation(std::string_view inInstanceName, uint inSteps)
{
	uint target = sFindSurface(inInstanceName);
	if (target == InvalidInstanceID || inInstanceName.empty())
		return false;

	mValidationTarget = inInstanceName;
	mRuntime.mInstanceID = target;
	mProfile.mEnabled = true;
	mProfile.mPaused = true;
	mResetRequested = true;
	mPendingSteps = inSteps;
	return true;
}

bool Fluid::Ready() const
{
	return mProfile.mEnabled && !mResetRequested && mRuntime.mDisplay.mResource != nullptr;
}

void Fluid::ReloadShaders()
{
	mReloadRequested = true;
}

void Fluid::Update()
{
	gConstants.mFluidInstanceID = InvalidInstanceID;
	if (!mProfile.mEnabled)
		return;
	if (!mValidationTarget.empty() && mRuntime.mInstanceID == InvalidInstanceID)
		return;

	if (mRuntime.mInstanceID == InvalidInstanceID && mResetRequested)
		mRuntime.mInstanceID = sDefaultSurface();

	// Compile only on first use or F5. Replace all passes together so a failed
	// edit cannot pair a new projection with an old divergence operator.
	if (mReloadRequested)
	{
		mReloadRequested = false;
		mCompileFailed = false;
		Shaders next;
		for (Shader* shader : { &next.mSeed, &next.mAddSources, &next.mDiffuse, &next.mDivergence, &next.mPressure,
								&next.mProject, &next.mAdvectVelocity, &next.mAdvectDye, &next.mDisplay })
		{
			if (!gRenderer.mCompiler.CompileShader(*shader))
			{
				mCompileFailed = true;
				break;
			}
		}
		if (!mCompileFailed)
		{
			mRuntime.mShaders = std::move(next);
			mDisplayDirty = true;
		}
	}
	if (!mRuntime.mShaders.mDisplay.mData.mPipelineState)
		return;

	if (!mRuntime.mDisplay.mResource)
	{
		for (Texture* texture : mRuntime.Textures())
			texture->Width(kSize).Height(kSize).Initialize();
		mRuntime.mInspect.Initialize();
	}

	gConstants.mFluidInstanceID = mRuntime.mInstanceID;
	if (!mProfile.mPaused && !mResetRequested)
		mPendingSteps = 1;

	if (mRuntime.mInstanceID != InvalidInstanceID && (mPendingSteps || mResetRequested || mDisplayDirty))
		gRenderer.mFrameResetRequested = true;
}

void Fluid::Render(ID3D12GraphicsCommandList4* inCommandList)
{
	if (!mProfile.mEnabled || !mRuntime.mDisplay.mResource)
		return;
	if (!mValidationTarget.empty() && mRuntime.mInstanceID == InvalidInstanceID)
		return;

	// Keep paused inspectors current across all frames in flight.
	if (!mResetRequested && !mPendingSteps && !mDisplayDirty && !mInspectDirty)
	{
		if (!gHeadless)
			mRuntime.mInspect.Readback(inCommandList);
		return;
	}

	for (Texture* texture : mRuntime.Textures())
		gBarrierTransition(inCommandList, texture->mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

	const auto& shaders = mRuntime.mShaders;
	RootConstants constants;
	constants.mData0 = uint4(kSize, std::bit_cast<uint>(kTimeStep), std::bit_cast<uint>(mProfile.mViscosity), std::bit_cast<uint>(mProfile.mStrength));
	constants.mData1.z = mProfile.mView;

	auto dispatch = [&](const Shader& shader)
	{
		gRenderer.Setup(shader, constants);
		inCommandList->Dispatch(kSize / 8, kSize / 8, 1);
		gBarrierUAV(inCommandList, nullptr);
	};

	auto relax = [&](const Shader& shader, int iterations)
	{
		for (int i = 0; i < iterations; ++i)
		{
			constants.mData1.x = 0;
			dispatch(shader);
			constants.mData1.x = 1;
			dispatch(shader);
		}
	};

	auto project = [&](bool afterAdvection)
	{
		constants.mData1.y = afterAdvection;
		dispatch(shaders.mDivergence);
		relax(shaders.mPressure, mProfile.mPressureIterations);
		dispatch(shaders.mProject);
	};

	if (mResetRequested)
	{
		dispatch(shaders.mSeed);
		mRuntime.mStepCount = 0;
		mResetRequested = false;
	}

	// Stam's velocity step. Advect dye with the final projected velocity.
	for (uint i = 0; i < mPendingSteps; ++i)
	{
		dispatch(shaders.mAddSources);
		if (mProfile.mViscosity > 0)
			relax(shaders.mDiffuse, 8);
		project(false);
		dispatch(shaders.mAdvectVelocity);
		project(true);
		dispatch(shaders.mAdvectDye);
		++mRuntime.mStepCount;
	}
	mPendingSteps = 0;

	constants.mData1.x = mRuntime.mStepCount;
	constants.mData1.w = mRuntime.mCell.y * kSize + mRuntime.mCell.x;
	{
		BarrierScope scope(inCommandList, mRuntime.mInspect.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		dispatch(shaders.mDisplay);
	}
	if (!gHeadless)
		mRuntime.mInspect.Readback(inCommandList);
	mInspectDirty = false;
	mDisplayDirty = false;
	for (Texture* texture : mRuntime.Textures())
		gBarrierTransition(inCommandList, texture->mResource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
}

void Fluid::Finalize()
{
	*this = Fluid{};
}

void Fluid::ImGuiShowMenus()
{
	using namespace ImGui;
	PushID("Fluid");

	Checkbox("Enable", &mProfile.mEnabled);
	if (mProfile.mEnabled)
	{
		if (mCompileFailed)
			TextUnformatted(Ready() ? "Compile failed. Using previous fluid shaders." : "Compile failed. Fix the fluid shader and press F5.");

		uint& target = mRuntime.mInstanceID;
		const char* name = target == InvalidInstanceID ? "No diffuse UV surface" : gScene.GetInstanceInfo(target).mName.c_str();
		if (BeginCombo("Surface", name))
		{
			for (int i = 0; i < gScene.GetInstanceCount(); ++i)
			{
				if (!sSupportsFluid(i))
					continue;
				PushID(i);
				if (Selectable(gScene.GetInstanceInfo(i).mName.c_str(), target == uint(i)))
					target = i;
				PopID();
			}
			EndCombo();
		}

		Checkbox("Pause", &mProfile.mPaused);
		SameLine();
		if (Button("Step"))
		{
			mProfile.mPaused = true;
			mPendingSteps = 1;
		}
		SameLine();
		if (Button("Reset"))
		{
			mResetRequested = true;
			mPendingSteps = 0;
		}

		Text("%u x %u   Step %u", kSize, kSize, mRuntime.mStepCount);
		TextUnformatted("dt = 1/60 s, one step per frame");
		SliderFloat("Viscosity", &mProfile.mViscosity, 0.0f, 0.005f, "%.5f", ImGuiSliderFlags_AlwaysClamp);
		SliderFloat("Jet strength", &mProfile.mStrength, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		SliderInt("Pressure sweeps", &mProfile.mPressureIterations, 1, 96, "%d", ImGuiSliderFlags_AlwaysClamp);

		if (IsItemHovered())
			SetTooltip("Each sweep updates red then black cells. Two pressure solves per step.");

		const char* views[] = { "Dye", "Velocity", "Pressure (dt/rho)", "Divergence before", "Divergence after" };
		if (Combo("Field", &mProfile.mView, views, IM_ARRAYSIZE(views)))
			mDisplayDirty = true;

		if (mProfile.mView == 1)
			TextUnformatted("Red = X, green = Y. Gray is zero.");
		else if (mProfile.mView >= 2)
			TextUnformatted("Red = positive, blue = negative.");
		if (Ready())
		{
			if (SliderInt2("Cell", &mRuntime.mCell.x, 0, kSize - 1, "%d", ImGuiSliderFlags_AlwaysClamp))
				mInspectDirty = true;
			float size = 8.5f * GetFontSize();
			auto handle = gGetFrameContext().mViewDescriptorHeap.GetGPUHandle(mRuntime.mDisplay.mSRVIndex);
			Image(reinterpret_cast<ImTextureID>(handle.ptr), ImVec2(size, size));
			ImVec2 p = GetItemRectMin();
			if (IsItemHovered())
			{
				SetTooltip("Click or drag to inspect a cell.");
				if (IsMouseDown(ImGuiMouseButton_Left))
				{
					ImVec2 mouse = GetMousePos();
					int2 cell = int2((mouse.x - p.x) * kSize / size, (mouse.y - p.y) * kSize / size);
					mRuntime.mCell = glm::clamp(cell, int2(0), int2(kSize - 1));
					mInspectDirty = true;
				}
			}
			ImVec2 center(p.x + (mRuntime.mCell.x + 0.5f) * size / kSize, p.y + (mRuntime.mCell.y + 0.5f) * size / kSize);
			GetWindowDrawList()->AddCircle(center, 4, IM_COL32_BLACK);
			GetWindowDrawList()->AddCircle(center, 3, IM_COL32_WHITE);

			SameLine();
			BeginGroup();
			uint frame = gGetFrameContextIndex();
			if (mRuntime.mReadbackValid[frame])
			{
				auto probe = mRuntime.mInspect.GetReadback<float4>(frame);
				Text("Cell (%.0f,%.0f) step %.0f", probe[0].x, probe[0].y, probe[0].w);
				Text("RGB %.3f %.3f %.3f", probe[2].x, probe[2].y, probe[2].z);
				Text("U,V %+.4f %+.4f", probe[1].x, probe[1].y);
				Text("p dt/rho %+.4e", probe[0].z);
				Text("Div in   %+.4e", probe[1].z);
				Text("Div out  %+.4e", probe[1].w);
			}
			mRuntime.mReadbackValid[frame] = true;
			EndGroup();
			if (TreeNode("Raw textures"))
			{
				for (Texture* texture : { &mRuntime.mDye, &mRuntime.mVelocity, &mRuntime.mPressure, &mRuntime.mDivergence })
					Texture1(*texture);
				TreePop();
			}
		}
	}
	PopID();
}
