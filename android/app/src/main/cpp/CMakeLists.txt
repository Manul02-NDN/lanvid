cmake_minimum_required(VERSION 3.22.1)
project(lanvid_android LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build only the LanVid Video + Stereo Audio shared SDK core (liblanvid_core.so, ARM64 NEON)
set(LANVID_SDK_COMPONENTS VIDEO CACHE STRING "" FORCE)
set(LANVID_ENABLE_NEON    ON    CACHE BOOL   "" FORCE)
set(LANVID_ENABLE_AVX2    OFF   CACHE BOOL   "" FORCE)
set(LANVID_BUILD_SHARED   ON    CACHE BOOL   "" FORCE)
set(LANVID_BUILD_TESTS    OFF   CACHE BOOL   "" FORCE)
set(LANVID_ULLC_LAB       ON    CACHE BOOL   "" FORCE)

get_filename_component(LANVID_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
add_subdirectory("${LANVID_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/lanvid_core_build")

set(ULLC_CODEC_DIR "${LANVID_ROOT}/../ullc-codec")
set(ULLC_ANDROID_TX_LIB "")
if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a" AND EXISTS "${ULLC_CODEC_DIR}/CMakeLists.txt")
  set(ULLC_BUILD_TESTS     OFF CACHE BOOL "" FORCE)
  set(ULLC_BUILD_LAB       OFF CACHE BOOL "" FORCE)
  set(ULLC_BUILD_GPU_BENCH OFF CACHE BOOL "" FORCE)
  add_subdirectory("${ULLC_CODEC_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/ullc_codec_build" EXCLUDE_FROM_ALL)
  foreach(_ullc_tgt ullc_normative ullc ullc_android_tx)
    if(TARGET ${_ullc_tgt})
      target_compile_options(${_ullc_tgt} PRIVATE -O3 -DNDEBUG)
    endif()
  endforeach()
  if(TARGET ullc_android_tx)
    set(ULLC_ANDROID_TX_LIB ullc_android_tx)
  endif()
endif()

add_library(lanvid_jni SHARED lanvid_jni.cpp)
target_compile_options(lanvid_jni PRIVATE -O3 -DNDEBUG)
target_include_directories(lanvid_jni PRIVATE
  "${LANVID_ROOT}/sdk/include"
  "${LANVID_ROOT}/src/lanvid"
  "${LANVID_ROOT}/src"
)
target_compile_definitions(lanvid_jni PRIVATE LANVID_USE_SHARED=1)
if(ULLC_ANDROID_TX_LIB)
  target_compile_definitions(lanvid_jni PRIVATE LANVID_HAS_ULLC_ANDROID_TX=1)
endif()
target_link_libraries(lanvid_jni PRIVATE
  lanvid_core_shared
  lanvid_ullc_lab
  ${ULLC_ANDROID_TX_LIB}
  android
  mediandk
  EGL
  GLESv2
  aaudio
  log
)
