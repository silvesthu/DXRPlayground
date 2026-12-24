#include "RenderValidation.h"
#include "Renderer/Renderer.h"

#include <bcrypt.h>
#include <cmath>

#pragma comment(lib, "bcrypt.lib")
#include <cwchar>
#include <iomanip>

namespace
{
    std::string sHashFile(const std::filesystem::path& inPath)
    {
        std::ifstream input(inPath, std::ios::binary | std::ios::ate);
        const auto size = input.tellg();
        if (size < 0 || size > UINT32_MAX)
            return {};
        std::vector<unsigned char> bytes(static_cast<size_t>(size));
        input.seekg(0);
        if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            return {};

        BCRYPT_ALG_HANDLE sha256 = nullptr;
        if (BCryptOpenAlgorithmProvider(&sha256, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
            return {};
        unsigned char hash[32];
        const auto status = BCryptHash(sha256, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), hash, sizeof(hash));
        BCryptCloseAlgorithmProvider(sha256, 0);
        if (status != 0)
            return {};
        std::string result;
        result.reserve(sizeof(hash) * 2);
        for (const auto byte : hash)
            result += std::format("{:02x}", byte);
        return result;
    }

    bool sParseUint(const std::wstring& inText, uint inMin, uint inMax, uint& outValue)
    {
        try
        {
            size_t parsed_chars = 0;
            unsigned long value = std::stoul(inText, &parsed_chars);
            if (parsed_chars != inText.size() || value < inMin || value > inMax)
                return false;
            outValue = static_cast<uint>(value);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::string sNarrowAscii(const std::wstring& inText)
    {
        std::string value;
        value.reserve(inText.size());
        for (wchar_t character : inText)
        {
            if (character < 0 || character > 0x7f)
                return {};
            value.push_back(static_cast<char>(character));
        }
        return value;
    }

    std::string sJsonEscape(std::string_view inText)
    {
        std::string escaped;
        for (char character : inText)
        {
            switch (character)
            {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default: escaped += character; break;
            }
        }
        return escaped;
    }

    const char* sSampleModeName(SampleMode inSampleMode)
    {
        switch (inSampleMode)
        {
        case SampleMode::Light: return "Light";
        case SampleMode::MIS: return "MIS";
        default: return "Unknown";
        }
    }
}

RenderValidation gRenderValidation;

void gCaptureValidationFrame()
{
    if (!gRenderValidation.IsEnabled() || gRenderValidation.ExitCode() != 0)
        return;

    std::string capture_error;
    if (!gRenderValidation.CaptureFrame(gCommandQueue, gRenderer.mRuntime.mScreenColorTexture.mResource.Get(), static_cast<uint>(gConstants.mCurrentFrameIndex), gConstants.mCurrentFrameWeight, capture_error))
    {
        gTrace(std::format("Render validation capture failed: {}\n", capture_error));
        gRenderValidation.Fail(4, capture_error);
        gHeadlessDone = true;
    }
    else if (gRenderValidation.IsComplete())
        gHeadlessDone = true;
}

void RenderValidation::Fail(int inExitCode, std::string_view inMessage)
{
    mExitCode = inExitCode;
    if (inMessage.empty())
        return;

    std::string message(inMessage);
    if (!message.ends_with('\n'))
        message += '\n';
    OutputDebugStringA(message.c_str());
    WriteFailure(message);
}

void RenderValidation::WriteFailure(std::string_view inMessage)
{
    if (mOptions.mOutputDirectory.empty())
        return;

    std::error_code error_code;
    if (!std::filesystem::exists(mOptions.mOutputDirectory, error_code))
    {
        std::filesystem::create_directories(mOptions.mOutputDirectory, error_code);
        if (error_code)
            return;
    }
    if (error_code || !std::filesystem::is_directory(mOptions.mOutputDirectory, error_code) || error_code)
        return;

    std::filesystem::path error_path = mOptions.mOutputDirectory / "error.txt";
    if (std::filesystem::exists(error_path, error_code) || error_code)
        return;

    if (!mStarted && std::filesystem::directory_iterator(mOptions.mOutputDirectory, error_code) != std::filesystem::directory_iterator())
        return;

    std::ofstream output(error_path, std::ios::binary);
    if (output)
        output.write(inMessage.data(), static_cast<std::streamsize>(inMessage.size()));
}
bool RenderValidation::ParseCommandLine(int inArgCount, wchar_t** inArgv, std::string& outError)
{
    bool validation_mode = false;
    const std::array<std::wstring_view, 21> validation_options =
    {
        L"--output", L"--scene", L"--width", L"--height", L"--initial",
        L"--temporal", L"--spatial", L"--settled-frames", L"--restir-enabled", L"--sample-mode", L"-restir-di-validation", L"--seed-index", L"--di-reference-samples", L"--max-depth", L"--sky-luts", L"--fluid-instance", L"--fluid-ticks",
        L"--sampling", L"--mitsuba-inspect", L"--mitsuba-inspect-depth", L"--mitsuba-inspect-all"
    };
    for (int index = 1; index < inArgCount; index++)
        validation_mode |= std::wstring_view(inArgv[index]) == L"--validate";

    if (!validation_mode)
    {
        std::wstring_view first_validation_option;
        for (int index = 1; index < inArgCount; index++)
        {
            std::wstring_view argument = inArgv[index];
            if (std::find(validation_options.begin(), validation_options.end(), argument) == validation_options.end())
                continue;

            if (first_validation_option.empty())
                first_validation_option = argument;
            if (argument == L"--output" && index + 1 < inArgCount && !std::wstring_view(inArgv[index + 1]).starts_with(L"--"))
                mOptions.mOutputDirectory = std::filesystem::path(inArgv[index + 1]);
        }
        if (!first_validation_option.empty())
        {
            outError = "Validation option requires --validate: " + sNarrowAscii(std::wstring(first_validation_option));
            mExitCode = 2;
            return false;
        }
        return true;
    }

    mOptions.mEnabled = true;
    std::set<std::wstring> seen_options;
    bool has_output = false;
    bool has_scene = false;
    bool has_width = false;
    bool has_height = false;
    bool has_initial = false;
    bool has_temporal = false;
    bool has_spatial = false;
    bool has_settled_frames = false;
    bool has_restir_enabled = false;

    for (int index = 1; index < inArgCount; index++)
    {
        std::wstring_view argument = inArgv[index];
        if (argument == L"--validate" || argument == L"-headless")
            continue;
        if (argument == L"--mitsuba-inspect-all")
        {
            if (!seen_options.insert(std::wstring(argument)).second)
            {
                outError = "Duplicate validation option: --mitsuba-inspect-all";
                mExitCode = 2;
                return false;
            }
            mOptions.mMitsubaInspectAll = true;
            continue;
        }
        if (!argument.starts_with(L"--"))
        {
            outError = "Unexpected validation argument";
            mExitCode = 2;
            return false;
        }
        if (++index >= inArgCount)
        {
            outError = "Validation option is missing a value";
            mExitCode = 2;
            return false;
        }

        std::wstring option(argument);
        if (!seen_options.insert(option).second)
        {
            outError = "Duplicate validation option: " + sNarrowAscii(option);
            mExitCode = 2;
            return false;
        }
        const std::wstring& value = inArgv[index];
        if (option == L"--output")
        {
            if (value.empty()) { outError = "Output directory is empty"; mExitCode = 2; return false; }
            mOptions.mOutputDirectory = std::filesystem::path(value);
            has_output = true;
        }
        else if (option == L"--scene")
        {
            mOptions.mScenePreset = sNarrowAscii(value);
            if (mOptions.mScenePreset.empty()) { outError = "Scene preset must use ASCII characters"; mExitCode = 2; return false; }
            has_scene = true;
        }
        else if (option == L"--width")
        {
            has_width = sParseUint(value, 1, 4096, mOptions.mScreenSize.x);
            if (!has_width) { outError = "Width must be in [1, 4096]"; mExitCode = 2; return false; }
        }
        else if (option == L"--height")
        {
            has_height = sParseUint(value, 1, 4096, mOptions.mScreenSize.y);
            if (!has_height) { outError = "Height must be in [1, 4096]"; mExitCode = 2; return false; }
        }
        else if (option == L"--initial")
        {
            has_initial = sParseUint(value, 1, 8, mOptions.mInitialSampleCount);
            if (!has_initial) { outError = "Initial sample count must be in [1, 8]"; mExitCode = 2; return false; }
        }
        else if (option == L"--temporal")
        {
            has_temporal = sParseUint(value, 0, 1, mOptions.mTemporalSampleCount);
            if (!has_temporal) { outError = "Temporal sample count must be 0 or 1"; mExitCode = 2; return false; }
        }
        else if (option == L"--spatial")
        {
            has_spatial = sParseUint(value, 0, 8, mOptions.mSpatialSampleCount);
            if (!has_spatial) { outError = "Spatial sample count must be in [0, 8]"; mExitCode = 2; return false; }
        }
        else if (option == L"--settled-frames")
        {
            has_settled_frames = sParseUint(value, 1, 4096, mOptions.mSettledFrameCount);
            if (!has_settled_frames) { outError = "Settled frame count must be in [1, 4096]"; mExitCode = 2; return false; }
        }
        else if (option == L"--sampling")
        {
            if (value != L"Legacy" && value != L"Mitsuba") { outError = "Sampling must be Legacy or Mitsuba"; mExitCode = 2; return false; }
            mOptions.mMitsubaSampling = value == L"Mitsuba";
        }
        else if (option == L"--mitsuba-inspect")
        {
            const std::string name = sNarrowAscii(value);
            bool found = false;
            for (uint i = 0; i <= static_cast<uint>(MitsubaInspect::Throughput); ++i)
            {
                const auto layer = static_cast<MitsubaInspect>(i);
                if (nameof::nameof_enum(layer) == name) { mOptions.mMitsubaInspect = layer; found = true; break; }
            }
            if (!found) { outError = "Unknown Mitsuba inspection layer: " + name; mExitCode = 2; return false; }
        }
        else if (option == L"--mitsuba-inspect-depth")
        {
            if (!sParseUint(value, 0, 64, mOptions.mMitsubaInspectDepth)) { outError = "Mitsuba inspection depth must be in [0, 64]"; mExitCode = 2; return false; }
        }
        else if (option == L"--restir-enabled")
        {
            uint enabled = 0;
            has_restir_enabled = sParseUint(value, 0, 1, enabled);
            if (!has_restir_enabled) { outError = "ReSTIR enabled must be 0 or 1"; mExitCode = 2; return false; }
            mOptions.mReSTIREnabled = enabled != 0;
        }
        else if (option == L"--sample-mode")
        {
            if (value == L"Light")
                mOptions.mSampleMode = SampleMode::Light;
            else if (value == L"MIS")
                mOptions.mSampleMode = SampleMode::MIS;
            else
            {
                outError = "Sample mode must be Light or MIS";
                mExitCode = 2;
                return false;
            }
        }
        else if (option == L"--seed-index")
        {
            if (!sParseUint(value, 0, 2147483647, mOptions.mSeedIndex)) { outError = "Seed index must be in [0, 2147483647]"; mExitCode = 2; return false; }
        }
        else if (option == L"--sky-luts")
        {
            uint enabled = 0;
            if (!sParseUint(value, 0, 1, enabled)) { outError = "Sky LUT capture must be 0 or 1"; mExitCode = 2; return false; }
            mOptions.mCaptureSkyLuts = enabled != 0;
        }
        else if (option == L"--max-depth")
        {
            if (!sParseUint(value, 1, 65, mOptions.mMaxDepth)) { outError = "Max depth must be in [1, 65]"; mExitCode = 2; return false; }
        }
        else if (option == L"--fluid-instance")
        {
            mOptions.mFluidInstance = sNarrowAscii(value);
            if (mOptions.mFluidInstance.empty() || !std::all_of(mOptions.mFluidInstance.begin(), mOptions.mFluidInstance.end(), [](char inCharacter) { return inCharacter >= ' ' && inCharacter <= '~'; }))
            {
                outError = "Fluid instance must be a nonempty printable ASCII scene instance name";
                mExitCode = 2;
                return false;
            }
        }
        else if (option == L"--fluid-ticks")
        {
            if (!sParseUint(value, 0, 64, mOptions.mFluidTicks)) { outError = "Fluid ticks must be in [0, 64]"; mExitCode = 2; return false; }
        }
        else if (option == L"--di-reference-samples")
        {
            if (!sParseUint(value, 0, 64, mOptions.mDIReferenceSampleCount)) { outError = "DI reference sample count must be in [0, 64]"; mExitCode = 2; return false; }
        }
        else
        {
            outError = "Unknown validation option: " + sNarrowAscii(option);
            mExitCode = 2;
            return false;
        }
    }

    const bool inspection = seen_options.contains(L"--mitsuba-inspect") || seen_options.contains(L"--mitsuba-inspect-depth") || mOptions.mMitsubaInspectAll;
    if (mOptions.mMitsubaSampling)
    {
        if (!has_output || !has_scene || has_width != has_height || !seen_options.contains(L"--seed-index") ||
            (has_settled_frames && mOptions.mSettledFrameCount != 1) || mOptions.mMaxDepth != 0 ||
            mOptions.mReSTIREnabled || mOptions.mTemporalSampleCount != 0 || mOptions.mSpatialSampleCount != 0 ||
            mOptions.mSampleMode != SampleMode::MIS || mOptions.mDIReferenceSampleCount != 0 ||
            mOptions.mCaptureSkyLuts || !mOptions.mFluidInstance.empty() || mOptions.mInitialSampleCount != 1 ||
            (mOptions.mMitsubaInspectAll && seen_options.contains(L"--mitsuba-inspect")))
        {
            outError = "Mitsuba validation requires output, scene and seed-index, paired dimensions if overridden, one frame, XML path depth, MIS without ReSTIR, and at most one inspection mode";
            mExitCode = 2;
            return false;
        }
        mOptions.mSettledFrameCount = 1;
    }
    else if (!(has_output && has_scene && has_width && has_height && has_settled_frames) || mOptions.mSettledFrameCount < 2 || inspection)
    {
        outError = "Legacy validation requires output, scene, width, height, and settled-frames in [2, 4096]. Mitsuba inspection requires --sampling Mitsuba";
        mExitCode = 2;
        return false;
    }

    if (seen_options.contains(L"--fluid-instance") != seen_options.contains(L"--fluid-ticks"))
    {
        outError = "Fluid validation requires both --fluid-instance and --fluid-ticks";
        mExitCode = 2;
        return false;
    }

    if (mOptions.mCaptureSkyLuts && mOptions.mScenePreset != "Hillaire20")
    {
        outError = "Sky LUT capture requires the Hillaire20 scene";
        mExitCode = 2;
        return false;
    }

    if (mOptions.mDIReferenceSampleCount > 0 && (mOptions.mReSTIREnabled || mOptions.mTemporalSampleCount != 0 || mOptions.mSpatialSampleCount != 0 || mOptions.mSampleMode != SampleMode::Light))
    {
        outError = "DI reference requires Light mode, ReSTIR disabled, and temporal/spatial reuse disabled";
        mExitCode = 2;
        return false;
    }
    std::error_code error_code;
    mOptions.mOutputDirectory = std::filesystem::absolute(mOptions.mOutputDirectory, error_code).lexically_normal();
    if (error_code)
    {
        outError = "Could not resolve validation output directory";
        mExitCode = 2;
        return false;
    }
    return true;
}

bool RenderValidation::Begin(std::string& outError)
{
    if (!mOptions.mEnabled)
        return true;

    std::error_code error_code;
    if (std::filesystem::exists(mOptions.mOutputDirectory, error_code))
    {
        if (error_code || !std::filesystem::is_directory(mOptions.mOutputDirectory, error_code) || error_code)
        {
            outError = "Validation output path exists and is not a directory";
            mExitCode = 3;
            return false;
        }
        if (std::filesystem::directory_iterator(mOptions.mOutputDirectory, error_code) != std::filesystem::directory_iterator() || error_code)
        {
            outError = "Validation output directory must be empty";
            mExitCode = 3;
            return false;
        }
    }
    else
    {
        std::filesystem::create_directories(mOptions.mOutputDirectory, error_code);
        if (error_code)
        {
            outError = "Could not create validation output directory";
            mExitCode = 3;
            return false;
        }
    }

    mStarted = true;
    return true;
}

void RenderValidation::SetSceneInfo(std::string_view inPreset, std::string_view inSourcePath, uint inInstanceCount, uint inLightCount, uint inRecursionDepthMax, float inEmissionBoost, bool inDummyFallback)
{
    mOptions.mScenePreset = std::string(inPreset);
    std::error_code error_code;
    std::filesystem::path path = inSourcePath.empty() ? std::filesystem::path() : std::filesystem::absolute(std::filesystem::path(inSourcePath), error_code);
    mSceneSourcePath = inSourcePath.empty() ? std::string() : (error_code ? std::string(inSourcePath) : path.lexically_normal().string());
    mInstanceCount = inInstanceCount;
    mLightCount = inLightCount;
    mRecursionDepthMax = inRecursionDepthMax;
    mEmissionBoost = inEmissionBoost;
    mDummyFallback = inDummyFallback;
}

bool RenderValidation::WriteCapture(ID3D12CommandQueue* inCommandQueue, ID3D12Resource* inScreenColor, std::string_view inName, CaptureInfo& outInfo, uint inFrameIndex, float inFrameWeight, std::string& outError)
{
    if (inCommandQueue == nullptr || inScreenColor == nullptr)
    {
        outError = "Validation capture has no command queue or screen-color texture";
        return false;
    }

    DirectX::ScratchImage image;
    HRESULT result = DirectX::CaptureTexture(inCommandQueue, inScreenColor, false, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (FAILED(result))
    {
        outError = std::format("DirectXTex CaptureTexture failed: 0x{:08x}", static_cast<uint32_t>(result));
        return false;
    }

    const DirectX::Image* captured_image = image.GetImage(0, 0, 0);
    if (captured_image == nullptr || captured_image->format != DXGI_FORMAT_R32G32B32A32_FLOAT || captured_image->width != mOptions.mScreenSize.x || captured_image->height != mOptions.mScreenSize.y || captured_image->rowPitch < size_t(mOptions.mScreenSize.x) * sizeof(float) * 4)
    {
        outError = "Captured screen-color image does not match the requested RGBA32F dimensions";
        return false;
    }

    std::filesystem::path output_path = mOptions.mOutputDirectory / inName;
    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output)
    {
        outError = "Could not open validation capture output";
        return false;
    }

    const size_t row_size = size_t(mOptions.mScreenSize.x) * sizeof(float) * 4;
    uint64_t non_finite_values = 0;
    for (uint row = 0; row < mOptions.mScreenSize.y; row++)
    {
        const uint8_t* pixels = captured_image->pixels + row * captured_image->rowPitch;
        const float* values = reinterpret_cast<const float*>(pixels);
        for (uint index = 0; index < mOptions.mScreenSize.x * 4; index++)
            non_finite_values += std::isfinite(values[index]) ? 0 : 1;
        output.write(reinterpret_cast<const char*>(pixels), static_cast<std::streamsize>(row_size));
        if (!output)
        {
            outError = "Failed while writing validation capture output";
            return false;
        }
    }
    output.close();

    std::error_code error_code;
    uint64_t expected_size = uint64_t(mOptions.mScreenSize.x) * mOptions.mScreenSize.y * sizeof(float) * 4;
    uint64_t actual_size = std::filesystem::file_size(output_path, error_code);
    if (error_code || actual_size != expected_size)
    {
        outError = "Validation capture has an unexpected file size";
        return false;
    }

    outInfo.mFrameIndex = inFrameIndex;
    outInfo.mAccumulatedFrames = inFrameIndex + 1;
    outInfo.mFrameWeight = inFrameWeight;
    outInfo.mNonFiniteValueCount = non_finite_values;
    return true;
}

bool RenderValidation::ConfigureMitsubaScene(const std::string& inPath, std::string& outError)
{
    if (!gReadMitsubaSettings(inPath, mMitsubaSettings, outError))
        return false;
    if (mOptions.mScreenSize.x == 0)
        mOptions.mScreenSize = mMitsubaSettings.mFilmSize;
    if (mOptions.mMitsubaInspectDepth >= mMitsubaSettings.mMaxDepth)
    {
        outError = "The Mitsuba inspection depth must be below the effective scene depth";
        return false;
    }
    return true;
}

bool RenderValidation::WriteManifest(std::string& outError)
{
    const char* sample_mode = sSampleModeName(mOptions.mSampleMode);
    std::ofstream output(mOptions.mOutputDirectory / "manifest.json", std::ios::binary | std::ios::trunc);
    if (!output)
    {
        outError = "Could not create validation manifest";
        return false;
    }

    output << std::setprecision(9)
        << "{\n"
        << "  \"schemaVersion\": 1,\n"
        << "  \"status\": \"complete\",\n"
        << "  \"scene\": {\n"
        << "    \"preset\": \"" << sJsonEscape(mOptions.mScenePreset) << "\",\n"
        << "    \"sourcePath\": \"" << sJsonEscape(mSceneSourcePath) << "\",\n"
        << "    \"instanceCount\": " << mInstanceCount << ",\n"
        << "    \"lightCount\": " << mLightCount << ",\n"
        << "    \"dummyFallback\": " << (mDummyFallback ? "true" : "false") << "\n"
        << "  },\n"
        << "  \"width\": " << mOptions.mScreenSize.x << ",\n"
        << "  \"height\": " << mOptions.mScreenSize.y << ",\n"
        << "  \"settledFrames\": " << mOptions.mSettledFrameCount << ",\n";
    if (mOptions.mMitsubaSampling)
    {
        const auto& settings = mMitsubaSettings;
        output << "  \"mitsuba\": {\n"
            << "    \"integrator\": \"" << (settings.mIntegrator == 2 ? "direct" : "path") << "\",\n"
            << "    \"sampler\": \"independent\", \"filter\": \"box\", \"sensor\": \"perspective\",\n"
            << "    \"baseSeed\": " << settings.mBaseSeed << ", \"seed\": " << mOptions.mSeedIndex
            << ", \"effectiveSeed\": " << settings.mBaseSeed + mOptions.mSeedIndex << ",\n"
            << "    \"xmlSampleCount\": " << settings.mXmlSampleCount << ", \"sampleCount\": 1,\n"
            << "    \"xmlWidth\": " << settings.mFilmSize.x << ", \"xmlHeight\": " << settings.mFilmSize.y << ",\n"
            << "    \"maxDepth\": " << settings.mMaxDepth << ", \"rrDepth\": "
            << (settings.mIntegrator == 2 ? "null" : std::to_string(settings.mRouletteDepth)) << ",\n"
            << "    \"fov\": " << settings.mFov << ", \"fovAxis\": \"" << settings.mFovAxis
            << "\", \"horizontalFov\": " << settings.HorizontalFov(mOptions.mScreenSize) << ",\n"
            << "    \"nearClip\": " << settings.mNearClip << ", \"farClip\": " << settings.mFarClip << ",\n"
            << "    \"inspectionDepth\": " << mOptions.mMitsubaInspectDepth
            << ", \"inspection\": \"" << nameof::nameof_enum(mOptions.mMitsubaInspect) << "\",\n"
            << "    \"inspectionLayers\": [";
        if (mOptions.mMitsubaInspectAll)
            for (uint i = 1; i <= static_cast<uint>(MitsubaInspect::Throughput); ++i)
                output << (i > 1 ? ", " : "") << "\"" << nameof::nameof_enum(static_cast<MitsubaInspect>(i)) << "\"";
        output << "],\n    \"sha256\": {";
        wchar_t executable[32768];
        const DWORD exe_size = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
        const std::filesystem::path exe_path = exe_size > 0 && exe_size < std::size(executable) ? executable : L"";
        const std::pair<std::string_view, std::filesystem::path> sources[] = {
            {"executable", exe_path},
            {"sceneXml", mSceneSourcePath},
            {"rayQuery", "Shader/Renderer/RayQuery.hpp"},
            {"shared", "Shader/Core/Shared.h"},
            {"sampling", "Shader/Renderer/MitsubaSampling.h"},
            {"transport", "Shader/Renderer/MitsubaTransport.h"},
            {"intersection", "Shader/Renderer/MitsubaIntersection.h"},
            {"inspection", "Shader/Validation/MitsubaInspect.h"},
        };
        for (size_t i = 0; i < std::size(sources); ++i)
        {
            const auto& [name, path] = sources[i];
            const auto hash = sHashFile(path);
            output << (i ? ",\n      " : "\n      ") << "\"" << name << "\": ";
            if (hash.empty())
                output << "null";
            else
                output << "\"" << hash << "\"";
        }
        output << "\n    }\n  },\n";
    }
    output << "  \"effectiveConfig\": {\n"
        << "    \"restirEnabled\": " << (mOptions.mReSTIREnabled ? "true" : "false") << ",\n"
        << "    \"initialSamples\": " << mOptions.mInitialSampleCount << ",\n"
        << "    \"temporalSamples\": " << mOptions.mTemporalSampleCount << ",\n"
        << "    \"spatialSamples\": " << mOptions.mSpatialSampleCount << ",\n"
        << "    \"sampleMode\": \"" << sample_mode << "\",\n"
        << "    \"accumulationMode\": \"Average\",\n"
        << "    \"recursionDepthMax\": " << mRecursionDepthMax << ",\n"
        << "    \"emissionBoost\": " << mEmissionBoost << ",\n"
        << "    \"seedIndex\": " << mOptions.mSeedIndex << ",\n"
        << "    \"directReference\": " << (mOptions.mDIReferenceSampleCount > 0 ? "true" : "false") << ",\n"
        << "    \"diReferenceSamples\": " << mOptions.mDIReferenceSampleCount << ",\n"
        << "    \"seedPolicy\": \"" << (mOptions.mMitsubaSampling
            ? "Mitsuba independent PCG32, XML base seed plus explicit render seed and wavefront pixel index"
            : "base=(x*1973+y*9277+frameIndex*26699)|1; nonzero seedIndex XORs seedIndex*0x9e3779b9; seedIndex=0 preserves base; fresh process starts frameIndex at 0") << "\"\n"
        << "  },\n"
        << "  \"output\": {\n"
        << "    \"format\": \"rgba32f\",\n"
        << "    \"channels\": [\"R\", \"G\", \"B\", \"A\"],\n"
        << "    \"endianness\": \"little\",\n"
        << "    \"rowOrder\": \"top-left-first\",\n"
        << "    \"linear\": " << (mOptions.mMitsubaInspect == MitsubaInspect::None ? "true" : "false") << ",\n"
        << "    \"colorStage\": \""
        << (mOptions.mMitsubaInspect == MitsubaInspect::None
            ? "ScreenColorTexture after Average accumulation and before composite/tonemap"
            : std::format("Mitsuba inspection {}", nameof::nameof_enum(mOptions.mMitsubaInspect))) << "\",\n"
        << "    \"preExposure\": " << (mOptions.mMitsubaInspect == MitsubaInspect::None ? "0.0001" : "null") << "\n"
        << "  },\n"
        << "  \"captures\": {\n"
        << "    \"first\": {\"file\": \"first.rgba32f\", \"frameIndex\": " << mFirstCapture.mFrameIndex << ", \"accumulatedFrames\": " << mFirstCapture.mAccumulatedFrames << ", \"frameWeight\": " << mFirstCapture.mFrameWeight << ", \"nonFiniteValues\": " << mFirstCapture.mNonFiniteValueCount << "},\n"
        << "    \"settled\": {\"file\": \"" << (mOptions.mMitsubaSampling ? "first.rgba32f" : "settled.rgba32f")
        << "\", \"frameIndex\": " << mSettledCapture.mFrameIndex << ", \"accumulatedFrames\": " << mSettledCapture.mAccumulatedFrames << ", \"frameWeight\": " << mSettledCapture.mFrameWeight << ", \"nonFiniteValues\": " << mSettledCapture.mNonFiniteValueCount << "}\n"
        << "  }\n"
        << "}\n";
    if (!output)
    {
        outError = "Failed while writing validation manifest";
        return false;
    }
    return true;
}

bool RenderValidation::CaptureFrame(ID3D12CommandQueue* inCommandQueue, ID3D12Resource* inScreenColor, uint inFrameIndex, float inFrameWeight, std::string& outError)
{
    if (!mStarted || mComplete)
        return mComplete;

    if (mOptions.mMitsubaSampling)
    {
        if (inFrameIndex != 0 || inFrameWeight != 1.0f)
        {
            outError = "Mitsuba capture did not render a single frame at sample index zero";
            return false;
        }
        if (mMitsubaNextLayer == 0)
        {
            if (!WriteCapture(inCommandQueue, inScreenColor, "first.rgba32f", mFirstCapture, inFrameIndex, inFrameWeight, outError))
                return false;
            mSettledCapture = mFirstCapture;
        }
        else
        {
            CaptureInfo layer_info;
            const auto layer = static_cast<MitsubaInspect>(mMitsubaNextLayer);
            const auto name = std::format("mitsuba-{}.rgba32f", nameof::nameof_enum(layer));
            if (!WriteCapture(inCommandQueue, inScreenColor, name, layer_info, inFrameIndex, inFrameWeight, outError))
                return false;
        }
        if (mOptions.mMitsubaInspectAll && mMitsubaNextLayer < static_cast<uint>(MitsubaInspect::Throughput))
        {
            ++mMitsubaNextLayer;
            gConstants.mMitsubaInspect = static_cast<MitsubaInspect>(mMitsubaNextLayer);
            gRenderer.mFrameResetRequested = true;
            return true;
        }
        mComplete = WriteManifest(outError);
        return mComplete;
    }

    if (inFrameIndex == 0 && !WriteCapture(inCommandQueue, inScreenColor, "first.rgba32f", mFirstCapture, inFrameIndex, inFrameWeight, outError))
    {
        mExitCode = 4;
        return false;
    }
    if (inFrameIndex + 1 == mOptions.mSettledFrameCount)
    {
        if (mFirstCapture.mAccumulatedFrames != 1 || !WriteCapture(inCommandQueue, inScreenColor, "settled.rgba32f", mSettledCapture, inFrameIndex, inFrameWeight, outError))
        {
            if (outError.empty()) outError = "Validation did not capture the first frame before the settled frame";
            mExitCode = 4;
            return false;
        }
        if ((mOptions.mCaptureSkyLuts && !WriteSkyLutCapture(inCommandQueue, outError)) ||
            (!mOptions.mFluidInstance.empty() && !WriteFluidCapture(inCommandQueue, outError)) ||
            !WriteManifest(outError))
        {
            mExitCode = 4;
            return false;
        }
        mComplete = true;
    }
    else if (inFrameIndex + 1 > mOptions.mSettledFrameCount)
    {
        outError = "Validation passed its requested settled frame without completing capture";
        mExitCode = 4;
        return false;
    }
    return true;
}
