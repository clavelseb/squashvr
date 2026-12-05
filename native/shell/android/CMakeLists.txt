# Squash VR native shell: the headset app's native library (arm64-v8a). Built by tools/build_android.sh with the NDK's
# toolchain: cmake -S android -B <build> -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake
#   -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared -DSHELL_DEPS=<deps> -DV8_DIR=<v8>
cmake_minimum_required(VERSION 3.22)
project(squashvr_android C CXX)
set(CMAKE_CXX_STANDARD 20)
set(SHELL_DEPS "" CACHE PATH "the shell's dependencies (tools/fetch_deps.sh)")
set(V8_DIR "" CACHE PATH "V8 for Android: include/ and libv8android.so (tools/fetch_deps.sh)")

# the core (shared with the Linux test build)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/.. core)
target_include_directories(shell_core PUBLIC "${V8_DIR}/include")
# V8 for Android was built with pointer compression and 31-bit small integers (no sandbox)
target_compile_definitions(shell_core PUBLIC V8_COMPRESS_POINTERS V8_31BIT_SMIS_ON_64BIT_ARCH)

add_library(v8android SHARED IMPORTED)
set_target_properties(v8android PROPERTIES IMPORTED_LOCATION "${V8_DIR}/libv8android.so")

# the OpenXR loader (Khronos), built from the SDK
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(DYNAMIC_LOADER ON CACHE BOOL "" FORCE)
add_subdirectory("${SHELL_DEPS}/OpenXR-SDK" openxr EXCLUDE_FROM_ALL)

add_library(native_app_glue STATIC "${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c")
target_include_directories(native_app_glue PUBLIC "${ANDROID_NDK}/sources/android/native_app_glue")

add_library(squashvr SHARED src/main.cpp)
target_include_directories(squashvr PRIVATE "${SHELL_DEPS}/OpenXR-SDK/include" "${CMAKE_BINARY_DIR}/openxr/include")
target_compile_options(squashvr PRIVATE -O2 -Wall -Wno-unused-function)
target_link_libraries(squashvr PRIVATE shell_core native_app_glue openxr_loader v8android android log EGL GLESv3 aaudio)
# the glue's entry point is called by Android, not by our code
target_link_options(squashvr PRIVATE "-u" "ANativeActivity_onCreate" "-Wl,--no-undefined")
