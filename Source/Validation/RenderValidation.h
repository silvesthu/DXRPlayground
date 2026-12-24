#pragma once

#include "Core/Common.h"
#include "Scene/MitsubaSettings.h"

struct RenderValidationOptions
{
    bool mEnabled = false;
    bool mReSTIREnabled = false;
    bool mCaptureSkyLuts = false;
    bool mMitsubaSampling = false;
    bool mMitsubaInspectAll = false;
    MitsubaInspect mMitsubaInspect = MitsubaInspect::None;
    uint mMitsubaInspectDepth = 0;
    std::filesystem::path mOutputDirectory;
    std::string mScenePreset;
    std::string mFluidInstance;
    uint mFluidTicks = 0;
    uint2 mScreenSize = { 0, 0 };
    uint mInitialSampleCount = 1;
    uint mSeedIndex = 0;
    uint mDIReferenceSampleCount = 0;
    uint mTemporalSampleCount = 0;
    uint mSpatialSampleCount = 0;
    uint mSettledFrameCount = 0;
    uint mMaxDepth = 0;
    SampleMode mSampleMode = SampleMode::MIS;
};

class RenderValidation
{
public:
    bool ParseCommandLine(int inArgCount, wchar_t** inArgv, std::string& outError);
    bool Begin(std::string& outError);
    bool ConfigureMitsubaScene(const std::string& inPath, std::string& outError);
    const MitsubaSettings& GetMitsubaSettings() const { return mMitsubaSettings; }
    void SetSceneInfo(std::string_view inPreset, std::string_view inSourcePath, uint inInstanceCount, uint inLightCount, uint inRecursionDepthMax, float inEmissionBoost, bool inDummyFallback);
    bool CaptureFrame(ID3D12CommandQueue* inCommandQueue, ID3D12Resource* inScreenColor, uint inFrameIndex, float inFrameWeight, std::string& outError);

    bool IsEnabled() const { return mOptions.mEnabled; }
    bool IsComplete() const { return mComplete; }
    int ExitCode() const { return mExitCode; }
    void Fail(int inExitCode, std::string_view inMessage = {});
    const RenderValidationOptions& Options() const { return mOptions; }

private:
    struct CaptureInfo
    {
        uint mFrameIndex = 0;
        uint mAccumulatedFrames = 0;
        float mFrameWeight = 0.0f;
        uint64_t mNonFiniteValueCount = 0;
    };

    bool WriteCapture(ID3D12CommandQueue* inCommandQueue, ID3D12Resource* inScreenColor, std::string_view inName, CaptureInfo& outInfo, uint inFrameIndex, float inFrameWeight, std::string& outError);
    bool WriteManifest(std::string& outError);
    bool WriteSkyLutCapture(ID3D12CommandQueue* inCommandQueue, std::string& outError);
    bool WriteFluidCapture(ID3D12CommandQueue* inCommandQueue, std::string& outError);
    void WriteFailure(std::string_view inMessage);

    RenderValidationOptions mOptions;
    MitsubaSettings mMitsubaSettings;
    uint mMitsubaNextLayer = 0;
    std::string mSceneSourcePath;
    uint mInstanceCount = 0;
    uint mLightCount = 0;
    bool mDummyFallback = false;
    uint mRecursionDepthMax = 0;
    float mEmissionBoost = 1.0f;
    CaptureInfo mFirstCapture;
    CaptureInfo mSettledCapture;
    bool mStarted = false;
    bool mComplete = false;
    int mExitCode = 0;
};

extern RenderValidation gRenderValidation;

void gCaptureValidationFrame();
