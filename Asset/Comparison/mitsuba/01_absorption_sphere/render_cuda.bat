@echo off
setlocal
set "MITSUBA_ROOT=C:\Data\Projects\_Reference\mitsuba3\build-cmake"
set "PATH=%MITSUBA_ROOT%\resources;%MITSUBA_ROOT%\Debug;%PATH%"
set "PYTHONPATH=%MITSUBA_ROOT%\resources\python;%PYTHONPATH%"

for %%F in ("absorption_sigma_0.xml" "absorption_sigma_0_25.xml" "absorption_sigma_0_5.xml" "absorption_sigma_1.xml" "absorption_sigma_2.xml") do (
    echo Rendering %%F with cuda_ad_rgb
    "%MITSUBA_ROOT%\Debug\mitsuba.exe" -m cuda_ad_rgb -t 16 -a "%MITSUBA_ROOT%\Debug\plugins" "%%F" -o "%%~nF.exr"
    if errorlevel 1 exit /b 1
)