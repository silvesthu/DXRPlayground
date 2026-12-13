@echo off
setlocal

set "ProjectDir=%~1"
set "TargetDir=%~2"
set "SourceDir=%~3"
if not defined SourceDir set "SourceDir=%ProjectDir%.."

REM Prepare Shader
mkdir "%SourceDir%\Shader\nvapi"
copy "%SourceDir%\Source\Thirdparty\nvapi\nvHLSLExtns.h" "%SourceDir%\Shader\nvapi"
copy "%SourceDir%\Source\Thirdparty\nvapi\nvHLSLExtnsInternal.h" "%SourceDir%\Shader\nvapi"
copy "%SourceDir%\Source\Thirdparty\nvapi\nvShaderExtnEnums.h" "%SourceDir%\Shader\nvapi"
mkdir "%SourceDir%\Shader\ShaderToHuman"
copy "%SourceDir%\Source\Thirdparty\ShaderToHuman\docs\include\*.hlsl" "%SourceDir%\Shader\ShaderToHuman"
mkdir "%SourceDir%\Shader\nanovdb"
copy "%SourceDir%\Source\Thirdparty\openvdb\nanovdb\PNanoVDB.h" "%SourceDir%\Shader\nanovdb"

REM Prepare Asset
if not exist "%SourceDir%\Asset\ArPragueSkyModelGround\SkyModelDataset.dat" powershell Expand-Archive "%SourceDir%\Asset\ArPragueSkyModelGround\SkyModelDataset.zip" -DestinationPath "%SourceDir%\Asset\ArPragueSkyModelGround"

REM Link Asset
if not exist "%TargetDir%Shader" mklink /D "%TargetDir%Shader" "%SourceDir%\Shader"
if not exist "%TargetDir%Asset" mklink /D "%TargetDir%Asset" "%SourceDir%\Asset"

exit /B 0
