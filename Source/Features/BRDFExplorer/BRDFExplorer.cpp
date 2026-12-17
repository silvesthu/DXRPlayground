#include "BRDFExplorer.h"
#include "Renderer/Renderer.h"
#include "Support/GUI/GUI.h"

void BRDFExplorer::Render(ID3D12GraphicsCommandList4* command_list)
{
	GPU_TIMING_SCOPE("BRDFSlice", command_list, &gStats.mGPUTimingMS.mBRDFSlice);

	gRenderer.Setup(mBRDFSliceShader);

	BarrierScope scope(command_list, mBRDFSliceTexture.mResource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	command_list->Dispatch(gAlignUpDiv(mBRDFSliceTexture.mWidth, 8u), gAlignUpDiv(mBRDFSliceTexture.mHeight, 8u), 1);

	gBarrierUAV(command_list, nullptr);
}

void BRDFExplorer::ImGuiShowMenus()
{
	using namespace ImGui;

	Texture1(mBRDFSliceTexture);

	ColorEdit3("BaseColor", &gConstants.mBRDFExplorer.mBaseColor.x);
	SliderFloat("Metallic", &gConstants.mBRDFExplorer.mMetallic, 0.0f, 1.0f);
	SliderFloat("Subsurface", &gConstants.mBRDFExplorer.mSubsurface, 0.0f, 1.0f);
	SliderFloat("Specular", &gConstants.mBRDFExplorer.mSpecular, 0.0f, 1.0f);
	SliderFloat("Roughness", &gConstants.mBRDFExplorer.mRoughness, 0.0f, 1.0f);
	SliderFloat("SpecularTint", &gConstants.mBRDFExplorer.mSpecularTint, 0.0f, 1.0f);
	SliderFloat("Anisotropic", &gConstants.mBRDFExplorer.mAnisotropic, 0.0f, 1.0f);
	SliderFloat("Sheen", &gConstants.mBRDFExplorer.mSheen, 0.0f, 1.0f);
	SliderFloat("SheenTint", &gConstants.mBRDFExplorer.mSheenTint, 0.0f, 1.0f);
	SliderFloat("Clearcoat", &gConstants.mBRDFExplorer.mClearcoat, 0.0f, 1.0f);
	SliderFloat("ClearcoatGloss", &gConstants.mBRDFExplorer.mClearcoatGloss, 0.0f, 1.0f);

	Separator();

	SliderAngle("PhiD", &gConstants.mBRDFExplorer.mPhiD, 0.0f, 180.0f);
	SliderFloat("Gamma", &gConstants.mBRDFExplorer.mGamma, 1.0f, 2.2f);

	Checkbox("Override Instance", (bool*)& gConstants.mBRDFExplorer.mOverrideInstance);

	if (Button("Reset"))
	{
		gConstants.mBRDFExplorer = {};
	}
}
