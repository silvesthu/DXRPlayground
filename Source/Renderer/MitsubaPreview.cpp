#include "MitsubaPreview.h"
#include "Renderer/Renderer.h"
#include "Scene/MitsubaSettings.h"
#include "Scene/Scene.h"

namespace
{
	struct LegacyPreviewControls
	{
		glm::mat4 mCamera;
		uint2 mSize;
		float mFov, mEmissionBoost;
		uint mMaxDepth, mRouletteDepth, mSeed, mReSTIREnabled;
		int mSequenceEnabled;
		SampleMode mSampleMode;
		OffsetMode mOffsetMode;
		AccumulationMode mAccumulationMode;
		VisualizeMode mVisualizeMode;
		DebugFlag mDebugFlag;
		int mFrameCount;
		bool mUnlimited, mPaused;
	};
	std::optional<LegacyPreviewControls> sLegacy;
	MitsubaSettings sSettings;
	glm::mat4 sCamera;
	uint sSeed = 0;
}

bool gMitsubaPreviewActive()
{
	return sLegacy.has_value();
}

uint2 gMitsubaPreviewFilmSize()
{
	return sSettings.mFilmSize;
}

bool gStartMitsubaPreview(uint inSeed, std::string& outError)
{
	if (gRenderer.mSequenceFrameRecording >= 0)
	{
		outError = "Finish recording the sequence before enabling Mitsuba 1 spp.";
		return false;
	}
	const auto& camera = gScene.GetSceneContent().mCameraTransform;
	const auto& preset = ScenePreset::sCurrent();
	if (!gReadMitsubaSettings(std::string(preset.mPath), sSettings, outError))
		return false;
	if (!camera || !gIsMitsubaCameraTransform(*camera) || gScene.GetSceneContent().mInstanceDatas.empty())
	{
		outError = "Mitsuba 1 spp requires an imported rigid perspective camera and scene geometry";
		return false;
	}

	sLegacy = LegacyPreviewControls{
		gConstants.mCameraTransform, gRenderer.mScreenSize, gCameraSettings.mHorizontalFovDegree, gConstants.mEmissionBoost,
		gConstants.mRecursionDepthCountMax, gConstants.mRussianRouletteDepth, gConstants.mReSTIR.mValidationSeedIndex,
		gConstants.mReSTIR.mEnabled, gConstants.mSequenceEnabled, gConstants.mSampleMode, gConstants.mOffsetMode,
		gConstants.mAccumulationMode, gConstants.mVisualizeMode, gConstants.mDebugFlag,
		gRenderer.mFrameCount, gRenderer.mFrameUnlimited, gRenderer.mFramePaused
	};
	sCamera = *camera;
	sSeed = inSeed;
	gRenderer.mScreenSizeRequested = sSettings.mFilmSize;
	gRenderer.mFrameCount = 1;
	gRenderer.mFrameUnlimited = false;
	gRenderer.mFramePaused = false;
	gRenderer.mFrameResetRequested = true;
	gUpdateMitsubaPreview();
	return true;
}

void gStopMitsubaPreview()
{
	if (!sLegacy)
		return;
	const auto& old = *sLegacy;
	gConstants.mMitsubaSampling = 0;
	gConstants.mCameraTransform = old.mCamera;
	gCameraSettings.mHorizontalFovDegree = old.mFov;
	gConstants.mEmissionBoost = old.mEmissionBoost;
	gConstants.mRecursionDepthCountMax = old.mMaxDepth;
	gConstants.mRussianRouletteDepth = old.mRouletteDepth;
	gConstants.mReSTIR.mValidationSeedIndex = old.mSeed;
	gConstants.mReSTIR.mEnabled = old.mReSTIREnabled;
	gConstants.mSequenceEnabled = old.mSequenceEnabled;
	gConstants.mSampleMode = old.mSampleMode;
	gConstants.mOffsetMode = old.mOffsetMode;
	gConstants.mAccumulationMode = old.mAccumulationMode;
	gConstants.mVisualizeMode = old.mVisualizeMode;
	gConstants.mDebugFlag = old.mDebugFlag;
	gRenderer.mFrameCount = old.mFrameCount;
	gRenderer.mFrameUnlimited = old.mUnlimited;
	gRenderer.mFramePaused = old.mPaused;
	gRenderer.mScreenSizeRequested = old.mSize;
	gRenderer.mFrameResetRequested = true;
	sLegacy.reset();
}

void gSetMitsubaPreviewSeed(uint inSeed)
{
	sSeed = inSeed;
	gRenderer.mFrameResetRequested = true;
}

void gUpdateMitsubaPreview()
{
	if (sLegacy)
		gApplyMitsubaSettings(sSettings, sCamera, gRenderer.mScreenSize, sSeed);
}
