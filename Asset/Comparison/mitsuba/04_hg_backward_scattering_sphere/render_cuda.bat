@echo off
setlocal
call "%~dp0..\FindMitsuba.bat"
if errorlevel 1 exit /b 2
pushd "%~dp0" || exit /b 3

for %%F in ("scattering_hg_backward.xml") do (
    echo Rendering %%F with cuda_ad_rgb
    "%MITSUBA_EXE%" -m cuda_ad_rgb -t 16 %MITSUBA_PLUGIN_ARG% "%%~fF" -o "%%~nF.exr"
    if errorlevel 1 (
        popd
        exit /b 1
    )
)
popd
exit /b 0
