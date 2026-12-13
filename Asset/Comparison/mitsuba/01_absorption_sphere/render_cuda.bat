@echo off
setlocal
call "%~dp0..\FindMitsuba.bat"
if errorlevel 1 exit /b 2
pushd "%~dp0" || exit /b 3

for %%F in ("absorption_sigma_0.xml" "absorption_sigma_0_25.xml" "absorption_sigma_0_5.xml" "absorption_sigma_1.xml" "absorption_sigma_2.xml") do (
    echo Rendering %%F with cuda_ad_rgb
    "%MITSUBA_EXE%" -m cuda_ad_rgb -t 16 %MITSUBA_PLUGIN_ARG% "%%~fF" -o "%%~nF.exr"
    if errorlevel 1 (
        popd
        exit /b 1
    )
)
popd
exit /b 0
