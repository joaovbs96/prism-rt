# A small Hydra host that renders with PrismRT. It needs only OpenUSD: the
# program finds PrismRT's render delegate when it runs (README.md).
#
#   cmake -S . -B build -DCMAKE_PREFIX_PATH=<OpenUSD install prefix>
#   cmake --build build --config RelWithDebInfo
cmake_minimum_required(VERSION 3.20)
project(HydraHost LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenGL REQUIRED)  # OpenUSD's targets name it, but its config does not look for it
find_package(pxr CONFIG REQUIRED)

add_executable(hydra_host main.cpp)
target_link_libraries(hydra_host PRIVATE usdImagingGL usdGeom usd hio hd plug tf)
