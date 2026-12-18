#include "RenderValidation.h"
#include "Features/Atmosphere/Atmosphere.h"

#include <iomanip>
#include <locale>

bool RenderValidation::WriteSkyLutCapture(ID3D12CommandQueue* inCommandQueue, std::string& outError)
{
    const auto& atmosphere = gConstants.mAtmosphere;
    if (atmosphere.mMode != AtmosphereMode::Hillaire20)
    {
        outError = "Hillaire20 LUTs were not rendered";
        return false;
    }

    const auto& sky = gAtmosphere.mRuntime.mHillaire20;
    const std::pair<const wchar_t*, const Texture*> captures[] =
    {
        { L"TransmittanceTex.dds", &sky.mTransmittanceTex },
        { L"MultiScattTex.dds", &sky.mMultiScattTex },
        { L"SkyViewLutTex.dds", &sky.mSkyViewLut },
        { L"AtmosphereCameraScatteringVolume.dds", &sky.mAtmosphereCameraScatteringVolume }
    };
    for (const auto& [name, texture] : captures)
    {
        if (!texture->mResource)
        {
            outError = "A Hillaire20 LUT resource is missing: " + std::filesystem::path(name).string();
            return false;
        }

        DirectX::ScratchImage image;
        constexpr auto state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
        HRESULT result = DirectX::CaptureTexture(inCommandQueue, texture->mResource.Get(), false, image, state, state);
        if (SUCCEEDED(result))
        {
            const auto path = mOptions.mOutputDirectory / name;
            result = DirectX::SaveToDDSFile(image.GetImages(), image.GetImageCount(), image.GetMetadata(),
                DirectX::DDS_FLAGS_FORCE_DX10_EXT, path.c_str());
        }
        if (FAILED(result))
        {
            outError = std::format("Sky LUT readback or DDS write failed for {}: 0x{:08x}",
                std::filesystem::path(name).string(), static_cast<uint32_t>(result));
            return false;
        }
    }

    std::ofstream output(mOptions.mOutputDirectory / "sky-profile.json", std::ios::binary | std::ios::trunc);
    output.imbue(std::locale::classic());
    output << std::setprecision(9);
    const auto rgb = [](float3 value) { return std::format("[{}, {}, {}]", value.x, value.y, value.z); };
    const auto& position = gConstants.CameraPosition();
    const auto& front = gConstants.CameraFront();
    output << "{\n"
        << "  \"scene\": \"Hillaire20\",\n"
        << "  \"width\": " << mOptions.mScreenSize.x << ",\n"
        << "  \"height\": " << mOptions.mScreenSize.y << ",\n"
        << "  \"cameraPosition\": " << rgb(float3(position)) << ",\n"
        << "  \"cameraFront\": " << rgb(float3(front)) << ",\n"
        << "  \"horizontalFovDegrees\": " << gCameraSettings.mHorizontalFovDegree << ",\n"
        << "  \"sunZenithRadians\": " << gConstants.mSunZenith << ",\n"
        << "  \"sunAzimuthRadians\": " << gConstants.mSunAzimuth << ",\n"
        << "  \"sceneScaleToKm\": " << atmosphere.mSceneScale << ",\n"
        << "  \"bottomRadiusKm\": " << atmosphere.mBottomRadius << ",\n"
        << "  \"topRadiusKm\": " << atmosphere.mTopRadius << ",\n"
        << "  \"solarIrradiance\": " << rgb(atmosphere.mSolarIrradiance) << ",\n"
        << "  \"groundAlbedo\": " << rgb(atmosphere.mGroundAlbedo) << ",\n"
        << "  \"rayleighScatteringPerKm\": " << rgb(atmosphere.mRayleighScattering) << ",\n"
        << "  \"mieScatteringPerKm\": " << rgb(atmosphere.mMieScattering) << ",\n"
        << "  \"mieExtinctionPerKm\": " << rgb(atmosphere.mMieExtinction) << ",\n"
        << "  \"ozoneExtinctionPerKm\": " << rgb(atmosphere.mOzoneExtinction) << ",\n"
        << "  \"miePhaseG\": " << atmosphere.mMiePhaseFunctionG << ",\n"
        << "  \"skyViewInLuminance\": " << (atmosphere.mHillaire20SkyViewInLuminance ? "true" : "false") << "\n"
        << "}\n";
    output.close();
    if (!output)
    {
        outError = "Could not write sky-profile.json";
        return false;
    }
    return true;
}
