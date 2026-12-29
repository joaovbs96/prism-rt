@echo off
setlocal EnableExtensions DisableDelayedExpansion
call "%~dp0env_setup.bat"
if errorlevel 1 exit /b 1
rem usdview's Hydra Settings dialog has no scroll bar: list the everyday settings there.
if not defined PRISM_HYDRA_SETTINGS set "PRISM_HYDRA_SETTINGS=basic"
rem usdview's own selection highlight needs PrismRT's tasks: the stock task cannot
rem highlight a single instance.
if not defined PRISM_HYDRA_NATIVE_TASKS set "PRISM_HYDRA_NATIVE_TASKS=1"
rem prismUsdview keeps usdview's saved colour correction and default dome light
rem unless these name a start-up state: this launcher starts in openColorIO with
rem the default dome light on. "saved" keeps usdview's own state.
if not defined PRISM_USDVIEW_COLOR_CORRECTION set "PRISM_USDVIEW_COLOR_CORRECTION=openColorIO"
if not defined PRISM_USDVIEW_DEFAULT_DOME_LIGHT set "PRISM_USDVIEW_DEFAULT_DOME_LIGHT=on"

rem No scene (or only options) given: open the bundled Cornell box through its camera
rem (usdview's free camera starts inside the sky for this scene).
set "FIRST=%~1"
if not defined FIRST goto :defaultscene
if "%FIRST:~0,1%"=="-" goto :defaultscene
"%PRISM_PKG%python\prism_python.exe" "%PRISM_PKG%usdview.py" %* --renderer PrismRT
exit /b %ERRORLEVEL%

:defaultscene
"%PRISM_PKG%python\prism_python.exe" "%PRISM_PKG%usdview.py" "%PRISM_PKG%bin\assets\scenes\CornellBox\CornellBox.usda" --camera /World/Camera %* --renderer PrismRT
exit /b %ERRORLEVEL%
