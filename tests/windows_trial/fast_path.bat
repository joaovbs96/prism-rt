@echo off
rem Checks in usdview that the previews of PrismRT stay on the graphics card (fast_path.py).
rem Double-click it, or: fast_path.bat [folder of the unpacked PrismRT package] [options]
setlocal EnableExtensions DisableDelayedExpansion
set "PKG="
set "MORE="
if not "%~1"=="" if exist "%~1\usdview.bat" goto :given
for /d %%D in ("%~dp0*") do call :look "%%~fD"
if not defined PKG for /d %%D in ("%~dp0*") do for /d %%E in ("%%~fD\*") do call :look "%%~fE"
if not defined PKG (
    echo There is no unpacked PrismRT package beside this file.
    echo Extract it here, or pull its folder with the mouse onto fast_path.bat.
    set "CODE=2"
    goto :end
)
if defined MORE (
    echo There is more than one PrismRT package here.
    echo Pull the folder of the right one with the mouse onto fast_path.bat.
    set "CODE=2"
    goto :end
)
call "%PKG%\prism_python.bat" "%~dp0fast_path.py" "%PKG%" %*
set "CODE=%ERRORLEVEL%"
goto :end

:given
set "PKG=%~f1"
call "%PKG%\prism_python.bat" "%~dp0fast_path.py" %*
set "CODE=%ERRORLEVEL%"

:end
echo.
if not defined FAST_PATH_NO_PAUSE pause
exit /b %CODE%

:look
if not exist "%~1\usdview.bat" exit /b 0
if not exist "%~1\prism_python.bat" exit /b 0
if defined PKG set "MORE=1"
set "PKG=%~1"
exit /b 0
