# gpu_shaderc on the game's own shaderc build (thirdparty/pcsx2-gs/shaderc.cmake: the version and options the GS compiles its
# shaders with). The main build makes it itself (src/CMakeLists.txt); this file builds it alone (the cloud kit keeps one).
cmake_minimum_required(VERSION 3.20)
project(gpu_shaderc C CXX)
set(CMAKE_CXX_STANDARD 20)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../../../../thirdparty/pcsx2-gs/shaderc.cmake")
add_executable(gpu_shaderc gpu_shaderc.cpp)
target_link_libraries(gpu_shaderc PRIVATE shaderc)
