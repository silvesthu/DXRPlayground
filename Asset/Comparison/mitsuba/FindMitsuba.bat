@echo off
rem Resolve Mitsuba from the repo-local validation build or PATH.
rem Called by scene render helpers; variables are returned in the caller's environment.
set "DXR_ROOT=%~dp0..\..\.."
for %%I in ("%DXR_ROOT%") do set "DXR_ROOT=%%~fI"
set "DXR_VALIDATION_DIR=%DXR_ROOT%\.validation\mitsuba"
set "MITSUBA_ROOT=%DXR_VALIDATION_DIR%\build-cmake"
set "MITSUBA_EXE="
set "MITSUBA_PLUGIN_ARG="

if exist "%MITSUBA_ROOT%\Debug\mitsuba.exe" (
    set "MITSUBA_EXE=%MITSUBA_ROOT%\Debug\mitsuba.exe"
    set "PATH=%MITSUBA_ROOT%\resources;%MITSUBA_ROOT%\Debug;%PATH%"
    set "PYTHONPATH=%MITSUBA_ROOT%\resources\python;%PYTHONPATH%"
    set MITSUBA_PLUGIN_ARG=-a "%MITSUBA_ROOT%\Debug\plugins"
)

if not defined MITSUBA_EXE (
    for /f "delims=" %%E in ('where.exe mitsuba.exe 2^>nul') do if not defined MITSUBA_EXE set "MITSUBA_EXE=%%E"
)

if not defined MITSUBA_EXE (
    echo Mitsuba executable not found. Place a build at "%MITSUBA_ROOT%\Debug\mitsuba.exe" or add mitsuba.exe to PATH.
    exit /b 2
)

exit /b 0
