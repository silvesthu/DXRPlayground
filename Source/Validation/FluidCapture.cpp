#include "RenderValidation.h"
#include "Features/Fluid/Fluid.h"

#include <iomanip>
#include <locale>

bool RenderValidation::WriteFluidCapture(ID3D12CommandQueue* inCommandQueue, std::string& outError)
{
    const auto& fluid = gFluid.mRuntime;
    if (!gFluid.Ready() || fluid.mStepCount != mOptions.mFluidTicks)
    {
        outError = std::format("Fluid did not complete the requested steps (expected {}, ran {})",
            mOptions.mFluidTicks, fluid.mStepCount);
        return false;
    }

    struct Field
    {
        const char* mName;
        const Texture& mTexture;
        size_t mChannels;
        DXGI_FORMAT mFormat;
    };
    constexpr auto rgba = DXGI_FORMAT_R32G32B32A32_FLOAT;
    const Field fields[] =
    {
        { "velocity", fluid.mVelocity, 2, rgba },
        { "dye", fluid.mDye, 4, rgba },
        { "pressure", fluid.mPressure, 1, DXGI_FORMAT_R32_FLOAT },
        { "divergence", fluid.mDivergence, 2, rgba },
        { "display", fluid.mDisplay, 4, rgba }
    };

    for (const Field& field : fields)
    {
        DirectX::ScratchImage capture;
        constexpr auto state = D3D12_RESOURCE_STATE_COMMON;
        if (!field.mTexture.mResource || FAILED(DirectX::CaptureTexture(
            inCommandQueue, field.mTexture.mResource.Get(), false, capture, state, state)))
        {
            outError = std::format("Fluid field readback failed for {}", field.mName);
            return false;
        }

        constexpr size_t size = Fluid::kSize;
        const size_t source_channels = field.mFormat == rgba ? 4 : 1;
        const auto* image = capture.GetImage(0, 0, 0);
        if (!image || image->format != field.mFormat || image->width != size || image->height != size ||
            image->rowPitch < size * source_channels * sizeof(float))
        {
            outError = std::format("Unexpected texture layout for fluid field {}", field.mName);
            return false;
        }

        std::ofstream output(mOptions.mOutputDirectory / std::format("fluid-{}.f32", field.mName),
            std::ios::binary | std::ios::trunc);
        std::array<float, size * 2> packed;
        for (size_t y = 0; y < size; ++y)
        {
            const auto* row = reinterpret_cast<const float*>(image->pixels + y * image->rowPitch);
            if (field.mChannels != source_channels)
            {
                // Export only the two physical lanes from RGBA32F GPU storage.
                for (size_t x = 0; x < size; ++x)
                    std::copy_n(row + x * source_channels, field.mChannels, packed.data() + x * field.mChannels);
                row = packed.data();
            }
            output.write(reinterpret_cast<const char*>(row), size * field.mChannels * sizeof(float));
        }
        output.close();
        if (!output)
        {
            outError = std::format("Could not write fluid field {}", field.mName);
            return false;
        }
    }

    std::ofstream metadata(mOptions.mOutputDirectory / "fluid.json", std::ios::binary | std::ios::trunc);
    metadata.imbue(std::locale::classic());
    metadata << std::setprecision(9)
        << "{\n  \"instance\": " << std::quoted(mOptions.mFluidInstance)
        << ",\n  \"ticks\": " << fluid.mStepCount
        << ",\n  \"dt\": " << Fluid::kTimeStep
        << ",\n  \"width\": " << Fluid::kSize
        << ",\n  \"height\": " << Fluid::kSize
        << ",\n  \"fields\": {";
    const char* separator = "\n";
    for (const Field& field : fields)
    {
        metadata << separator << "    " << std::quoted(field.mName) << ": {\"file\": \"fluid-" << field.mName
            << ".f32\", \"channels\": " << field.mChannels << "}";
        separator = ",\n";
    }
    metadata << "\n  }\n}\n";
    metadata.close();
    if (!metadata)
    {
        outError = "Could not write fluid.json";
        return false;
    }
    return true;
}
