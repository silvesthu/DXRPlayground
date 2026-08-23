@echo off
setlocal
set "MITSUBA_ROOT=C:\Data\Projects\_Reference\mitsuba3\build-cmake"
set "PATH=%MITSUBA_ROOT%\resources;%MITSUBA_ROOT%\Debug;%PATH%"
set "PYTHONPATH=%MITSUBA_ROOT%\resources\python;%PYTHONPATH%"

for %%F in ("scattering_hg_backward.xml") do (
    echo Rendering %%F with cuda_ad_rgb
    "%MITSUBA_ROOT%\Debug\mitsuba.exe" -m cuda_ad_rgb -t 16 -a "%MITSUBA_ROOT%\Debug\plugins" "%%F" -o "%%~nF.exr"
    if errorlevel 1 exit /b 1
)