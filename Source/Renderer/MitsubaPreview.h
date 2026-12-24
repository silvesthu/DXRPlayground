#pragma once

#include "Core/Common.h"

bool gMitsubaPreviewActive();
uint2 gMitsubaPreviewFilmSize();
bool gStartMitsubaPreview(uint inSeed, std::string& outError);
void gStopMitsubaPreview();
void gSetMitsubaPreviewSeed(uint inSeed);
void gUpdateMitsubaPreview();
