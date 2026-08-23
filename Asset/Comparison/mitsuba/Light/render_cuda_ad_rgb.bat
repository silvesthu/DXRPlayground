@echo off
setlocal

set "SCENE=%~dp0side_square_light_rough_conductor.xml"
set "OUTPUT=%~dp0side_square_light_rough_conductor.exr"

pushd "C:\Data\Projects\AIPlayground" || exit /b 1
uv run mitsuba -m cuda_ad_rgb "%SCENE%" -o "%OUTPUT%"
set "STATUS=%ERRORLEVEL%"
popd
exit /b %STATUS%
