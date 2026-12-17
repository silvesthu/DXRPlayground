#pragma once

#include <filesystem>
#include <string_view>

std::filesystem::path gEnsureDumpDirectoryExists();
void gOpenDumpDirectoryInExplorer();
void gOpenSceneDirectoryInExplorer(std::string_view inPath);
void gDumpLuminance();
void gCaptureRequestedTexture();
void gCaptureSequenceFrame();
