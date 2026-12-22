# A consumer that requires a component a release package does not carry (run_release_test.cmake): its
# configure must fail with a message naming the component and what the package carries.
cmake_minimum_required(VERSION 3.20)
project(PrismSdkMissingComponent LANGUAGES NONE)
find_package(Prism CONFIG REQUIRED COMPONENTS io)
