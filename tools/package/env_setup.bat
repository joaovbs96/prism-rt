rem Shared by the package launchers (call "%~dp0env_setup.bat"). Everything is
rem relative to this file, so the folder can be extracted anywhere. Inherited
rem PXR_*, PYTHON* and Qt settings, and the PRISM_* variables that name a part
rem of an installation, are cleared so a developer machine cannot change what
rem the package loads. The other PRISM_* variables are settings and stay
rem (docs/environment.md, In the packages).
for %%V in (PRISM_DLL_PATH PRISM_DXC PRISM_DXC_DEFAULT PRISM_MATERIALX_LIBRARY_PATH PRISM_MATERIALX_MDL
            PRISM_MDL_SDK_LIBRARY PRISM_MDL_SDK_ROOT PRISM_SHADER_DIR PRISM_SHADER_PACK
            PRISM_VK_OIDN_WEIGHTS) do set "%%V="
for /f "delims==" %%V in ('set PXR_ 2^>nul') do set "%%V="
for /f "delims==" %%V in ('set PYTHON 2^>nul') do set "%%V="
for /f "delims==" %%V in ('set QT_ 2^>nul') do set "%%V="
set "MDL_SDK_ROOT="
set "PRISM_PKG=%~dp0"

set "PRISM_DLLS=%PRISM_PKG%bin;%PRISM_PKG%usd\lib;%PRISM_PKG%python;%PRISM_PKG%python\DLLs;%PRISM_PKG%python\Lib\site-packages\PySide6;%PRISM_PKG%mdl\bin;%PRISM_PKG%dxc"
set "PATH=%PRISM_DLLS%;%SystemRoot%\System32;%SystemRoot%"
set "PXR_USD_WINDOWS_DLL_PATH=%PRISM_DLLS%"

set "PYTHONHOME=%PRISM_PKG%python"
set "PYTHONPATH=%PRISM_PKG%usd\lib\python;%PRISM_PKG%python\Lib\site-packages;%PRISM_PKG%lib\usd\plugins\prism\usdview_plugins"
set "PYTHONNOUSERSITE=1"
set "PYOPENGL_USE_ACCELERATE=0"
set "QT_PLUGIN_PATH=%PRISM_PKG%python\Lib\site-packages\PySide6\plugins"

set "PXR_PLUGINPATH_NAME=%PRISM_PKG%lib\usd\plugins\prism\resources;%PRISM_PKG%lib\usd\plugins\prism\usdview_plugins\prismUsdview"

set "PRISM_MATERIALX_LIBRARY_PATH=%PRISM_PKG%materialx\libraries"
rem OpenUSD's MaterialX plugin (usdMtlx) otherwise looks in the build machine's MaterialX.
set "PXR_MTLX_STDLIB_SEARCH_PATHS=%PRISM_PKG%materialx\libraries"
set "PRISM_MATERIALX_MDL=%PRISM_PKG%materialx\libraries\mdl"
set "PRISM_MATERIALX_MDL_LIBRARIES=%PRISM_PKG%materialx\libraries\mdl"
set "MDL_SDK_ROOT=%PRISM_PKG%mdl"
set "PRISM_MDL_SDK_ROOT=%PRISM_PKG%mdl"
set "PRISM_DXC_DEFAULT=%PRISM_PKG%dxc\dxc.exe"

rem Shader and material caches persist between runs (and between versions of
rem this package) under the user profile. Set PRISM_CACHE_DIR before running
rem a launcher to move them.
if not defined PRISM_CACHE_DIR set "PRISM_CACHE_DIR=%LOCALAPPDATA%\PrismRT\cache"
rem Colour management: PrismRT's default OpenColorIO config, also used by
rem usdview's openColorIO colour correction. Set OCIO to another config or URI
rem before running a launcher to change both.
rem With the studio config, usdview starts on its Un-tone-mapped view: OpenUSD's
rem colour correction cannot apply the config's default ACES 2.0 views (they need
rem LUT textures it does not create) and shows a black viewport. A
rem PRISM_USDVIEW_OCIO_VIEW set before running a launcher wins; default keeps
rem the config's default view.
if not defined OCIO (
    set "OCIO=ocio://studio-config-latest"
    if not defined PRISM_USDVIEW_OCIO_VIEW set "PRISM_USDVIEW_OCIO_VIEW=Un-tone-mapped"
)
rem usdview starts in openColorIO; PRISM_USDVIEW_COLOR_CORRECTION=sRGB,
rem disabled or saved (usdview's last mode) chooses otherwise, and
rem PRISM_USDVIEW_OCIO_VIEW (with PRISM_USDVIEW_OCIO_DISPLAY) another view.
rem usdview starts with its default dome light enabled (PrismRT uses it only
rem for stages without lights of their own); PRISM_USDVIEW_DEFAULT_DOME_LIGHT=off
rem starts with it disabled, saved keeps usdview's last setting.
rem The device is chosen automatically (Vulkan GPU, else CPU). Override it with
rem PRISM_DEVICE=cpu or vulkan.
if /i "%PRISM_DEVICE%"=="cpu" set "PRISM_DISABLE_VULKAN=1"
