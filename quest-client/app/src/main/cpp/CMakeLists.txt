cmake_minimum_required(VERSION 3.22.1)
project(qvd LANGUAGES C CXX)

find_package(OpenXR REQUIRED CONFIG)

add_library(native_app_glue STATIC ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC ${ANDROID_NDK}/sources/android/native_app_glue)

add_library(qvd SHARED main.cpp net.cpp decoder.cpp ui.cpp audio.cpp)
target_include_directories(qvd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../protocol ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../shared)
# Always optimise: the UI is rasterised on the CPU and debug (-O0) builds drop frames.
target_compile_options(qvd PRIVATE -Wall -Wno-missing-field-initializers -O2)
# Release-friendly builds: no absolute paths of the build machine in __FILE__ / debug info.
get_filename_component(QVD_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
target_compile_options(qvd PRIVATE -ffile-prefix-map=${QVD_REPO_ROOT}=.)
# Keep the NativeActivity entry point from being stripped.
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")
target_link_libraries(qvd PRIVATE native_app_glue OpenXR::openxr_loader android log EGL GLESv3 mediandk nativewindow aaudio)
