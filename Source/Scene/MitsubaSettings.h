#pragma once

#include "Core/Common.h"

struct MitsubaSettings
{
	uint2 mFilmSize = {};
	uint mIntegrator = 0;
	uint mMaxDepth = 0;
	uint mRouletteDepth = 0;
	uint mBaseSeed = 0;
	uint mXmlSampleCount = 0;
	float mFov = 0.0f;
	std::string mFovAxis;
	float mNearClip = 0.01f;
	float mFarClip = 10000.0f;

	float HorizontalFov(uint2 inSize) const;
};

bool gReadMitsubaSettings(const std::string& inFilename, MitsubaSettings& outSettings, std::string& outError);
bool gIsMitsubaCameraTransform(const glm::mat4& inTransform);
void gApplyMitsubaSettings(const MitsubaSettings& inSettings, const glm::mat4& inCamera, uint2 inSize, uint inSeed);
