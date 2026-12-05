# Squash VR native shell.
#   Headset app (Android, arm64-v8a, NDK):  android/CMakeLists.txt includes this file for the core.
#   Linux test build (a Node addon):        cmake -S . -B build-linux -DSHELL_LINUX_TEST=ON -DSHELL_DEPS=<deps>
cmake_minimum_required(VERSION 3.22)
project(squash_shell C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SHELL_DEPS "${CMAKE_CURRENT_LIST_DIR}/../deps" CACHE PATH "plutovg, opus, OpenXR-SDK, EGL-Registry, OpenGL-Registry, v8 headers")
option(SHELL_LINUX_TEST "Build the Linux test addon" OFF)

# ---- PlutoVG (2D canvas)
file(GLOB PLUTOVG_SRC "${SHELL_DEPS}/plutovg/source/*.c")
add_library(plutovg STATIC ${PLUTOVG_SRC})
target_include_directories(plutovg PUBLIC "${SHELL_DEPS}/plutovg/include")
target_compile_definitions(plutovg PUBLIC PLUTOVG_BUILD_STATIC)
target_compile_options(plutovg PRIVATE -O2 -w)
if(NOT MSVC)
  target_link_libraries(plutovg PRIVATE m)
endif()

# ---- libopus (the voice and the court sounds are Ogg Opus)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${SHELL_DEPS}/opus" opus EXCLUDE_FROM_ALL)

# ---- the core (V8 headers come from the platform's target: Node's on Linux, the Android V8 build's on the headset)
add_library(shell_core STATIC
  src/core/runtime.cpp
  src/core/audio.cpp
  src/core/canvas.cpp
  src/core/gl_bind.cpp)
target_include_directories(shell_core PUBLIC src/core "${SHELL_DEPS}/OpenGL-Registry/api" "${SHELL_DEPS}/EGL-Registry/api")
target_link_libraries(shell_core PUBLIC plutovg opus)
target_compile_options(shell_core PRIVATE -O2 -Wall -Wno-unused-parameter -Wno-deprecated-declarations)

if(SHELL_LINUX_TEST)
  set(NODE_INCLUDE "/opt/node22/include/node" CACHE PATH "Node's headers")
  target_include_directories(shell_core PUBLIC "${NODE_INCLUDE}")
  add_library(shell_addon SHARED linux/harness.cpp)
  set_target_properties(shell_addon PROPERTIES PREFIX "" SUFFIX ".node" OUTPUT_NAME "shell")
  target_compile_definitions(shell_addon PRIVATE NODE_GYP_MODULE_NAME=shell BUILDING_NODE_EXTENSION)
  target_compile_options(shell_addon PRIVATE -O2 -Wno-deprecated-declarations)
  find_library(EGL_LIB NAMES EGL libEGL.so.1 PATHS /usr/lib/x86_64-linux-gnu REQUIRED)
  find_library(GLES_LIB NAMES GLESv2 libGLESv2.so.2 PATHS /usr/lib/x86_64-linux-gnu REQUIRED)
  target_link_libraries(shell_addon PRIVATE shell_core ${EGL_LIB} ${GLES_LIB} pthread)
  target_link_options(shell_addon PRIVATE -Wl,--unresolved-symbols=ignore-all)
endif()
