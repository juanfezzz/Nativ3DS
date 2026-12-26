# The HOME Menu and the titles it runs, on Windows x64 with the portable LLVM-MinGW tools. home_menu/build.ps1
# (or build.cmd) prepares and configures it in build/home-menu.
cmake_minimum_required(VERSION 3.24)
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
project(HomeMenu3DS LANGUAGES C CXX)
set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/build/upstream") # scripts/prepare_upstream.ps1
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/kit.txt")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
set(SDL3_DIR "${UPSTREAM}/SDL3-3.4.0/cmake")
find_package(SDL3 REQUIRED CONFIG COMPONENTS SDL3)
option(HOME_FAST_BUILD "Disable optimization for shorter iteration builds" OFF)
add_subdirectory(home_menu)
