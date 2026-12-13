@echo off
setlocal
call "%~dp0..\FindMitsuba.bat"
if errorlevel 1 exit /b 2
pushd "%~dp0" || exit /b 3

echo Rendering side_square_light_rough_conductor.xml with cuda_ad_rgb
"%MITSUBA_EXE%" -m cuda_ad_rgb -t 16 %MITSUBA_PLUGIN_ARG% "side_square_light_rough_conductor.xml" -o "side_square_light_rough_conductor.exr"
set "STATUS=%ERRORLEVEL%"
popd
exit /b %STATUS%
