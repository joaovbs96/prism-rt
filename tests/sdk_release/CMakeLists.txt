# A program built against the SDK of a release package (prism_sdk_release_test, run_release_test.cmake):
# find_package(Prism CONFIG) on the package alone, and one CPU render through Prism::prism. The source is
# the core program of tests/sdk_package.
cmake_minimum_required(VERSION 3.20)
# As the main project: a user-wide 'vcpkg integrate install' would copy its own libraries beside the programs.
if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    list(APPEND CMAKE_VS_GLOBALS "VcpkgEnabled=false")
endif()
project(PrismSdkRelease LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Prism 1.0 CONFIG REQUIRED)
add_executable(prism_release_core "${CMAKE_CURRENT_SOURCE_DIR}/../sdk_package/core.cpp")
target_link_libraries(prism_release_core PRIVATE Prism::prism)

# The usd component's targets file ships too; its library links OpenUSD, which a package does not carry
# headers for, so it is only checked for presence here.
