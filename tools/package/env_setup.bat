rem Shared by the package launchers (call "%~dp0env_setup.bat"). Everything is
rem relative to this file, so the folder can be extracted anywhere. Inherited
rem PRISM_*, PXR_*, PYTHON* and Qt settings are cleared so a developer
rem machine cannot change what the package loads. The user settings this
rem package documents are kept: PRISM_CACHE_DIR, PRISM_DEVICE, PRISM_HYDRA_NATIVE_TASKS,
rem PRISM_HYDRA_SETTINGS and the PRISM_USDVIEW_* settings below.
set "_prism_keep_CACHE_DIR=%PRISM_CACHE_DIR%"
set "_prism_keep_DEVICE=%PRISM_DEVICE%"
set "_prism_keep_HYDRA_NATIVE_TASKS=%PRISM_HYDRA_NATIVE_TASKS%"
set "_prism_keep_HYDRA_SETTINGS=%PRISM_HYDRA_SETTINGS%"
set "_prism_keep_USDVIEW_COLOR_CORRECTION=%PRISM_USDVIEW_COLOR_CORRECTION%"
set "_prism_keep_USDVIEW_OCIO_DISPLAY=%PRISM_USDVIEW_OCIO_DISPLAY%"
set "_prism_keep_USDVIEW_OCIO_VIEW=%PRISM_USDVIEW_OCIO_VIEW%"
set "_prism_keep_USDVIEW_DEFAULT_DOME_LIGHT=%PRISM_USDVIEW_DEFAULT_DOME_LIGHT%"
set "PRISM_PKG=%~dp0"
for /f "delims==" %%V in ('set PRISM_ 2^>nul') do set "%%V="
if defined _prism_keep_CACHE_DIR set "PRISM_CACHE_DIR=%_prism_keep_CACHE_DIR%"
set "_prism_keep_CACHE_DIR="
if defined _prism_keep_DEVICE set "PRISM_DEVICE=%_prism_keep_DEVICE%"
set "_prism_keep_DEVICE="
if defined _prism_keep_HYDRA_NATIVE_TASKS set "PRISM_HYDRA_NATIVE_TASKS=%_prism_keep_HYDRA_NATIVE_TASKS%"
set "_prism_keep_HYDRA_NATIVE_TASKS="
if defined _prism_keep_HYDRA_SETTINGS set "PRISM_HYDRA_SETTINGS=%_prism_keep_HYDRA_SETTINGS%"
set "_prism_keep_HYDRA_SETTINGS="
if defined _prism_keep_USDVIEW_COLOR_CORRECTION set "PRISM_USDVIEW_COLOR_CORRECTION=%_prism_keep_USDVIEW_COLOR_CORRECTION%"
set "_prism_keep_USDVIEW_COLOR_CORRECTION="
if defined _prism_keep_USDVIEW_OCIO_DISPLAY set "PRISM_USDVIEW_OCIO_DISPLAY=%_prism_keep_USDVIEW_OCIO_DISPLAY%"
set "_prism_keep_USDVIEW_OCIO_DISPLAY="
if defined _prism_keep_USDVIEW_OCIO_VIEW set "PRISM_USDVIEW_OCIO_VIEW=%_prism_keep_USDVIEW_OCIO_VIEW%"
set "_prism_keep_USDVIEW_OCIO_VIEW="
if defined _prism_keep_USDVIEW_DEFAULT_DOME_LIGHT set "PRISM_USDVIEW_DEFAULT_DOME_LIGHT=%_prism_keep_USDVIEW_DEFAULT_DOME_LIGHT%"
set "_prism_keep_USDVIEW_DEFAULT_DOME_LIGHT="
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
set "PRISM_DXC=%PRISM_PKG%dxc\dxc.exe"
rem The Vulkan shaders compiled with this DXC.
if exist "%PRISM_PKG%bin\prism_shaders.pack" set "PRISM_SHADER_PACK=%PRISM_PKG%bin\prism_shaders.pack"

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
