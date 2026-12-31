cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  # Embed debug info in .obj (/Z7) on MSVC so parallel builds don't contend on mspdbsrv.exe.
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "" FORCE)
endif()

project(lanvid VERSION 3.1.0 LANGUAGES CXX)
if(APPLE)
  enable_language(OBJCXX)
endif()

set(LANVID_SDK_VERSION    "3.1.0")
set(LANVID_SDK_VER_MAJOR  3)
set(LANVID_SDK_VER_MINOR  1)
set(LANVID_SDK_VER_PATCH  0)

set(CROSSLINK_SDK_VERSION   "1.0.0")
set(CROSSLINK_SDK_VER_MAJOR 1)
set(CROSSLINK_SDK_VER_MINOR 0)
set(CROSSLINK_SDK_VER_PATCH 0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(FetchContent)
include(cmake/CompilerFlags.cmake)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------- Selectable SDK protocol components
# Three install / build modes:
#   ALL   — build & install both LanVid (Video + Stereo Audio) and CrossLink (64ch AoIP + MIDI + Grid)
#   VIDEO — build & install ONLY LanVid Video + Stereo Audio SDK
#   AUDIO — build & install ONLY CrossLink Audio / MIDI / Grid SDK
set(LANVID_SDK_COMPONENTS "ALL" CACHE STRING
  "SDK protocols to build/install: ALL, VIDEO (LanVid), AUDIO (CrossLink)")
set_property(CACHE LANVID_SDK_COMPONENTS PROPERTY STRINGS ALL VIDEO AUDIO)
string(TOUPPER "${LANVID_SDK_COMPONENTS}" _SDK_COMP_UPPER)

if(NOT _SDK_COMP_UPPER MATCHES "^(ALL|VIDEO|AUDIO)$")
  message(FATAL_ERROR
    "Invalid LANVID_SDK_COMPONENTS='${LANVID_SDK_COMPONENTS}'. Expected one of: ALL, VIDEO, AUDIO.")
endif()

option(LANVID_BUILD_VIDEO    "Build LanVid Video + Stereo Audio SDK (when LANVID_SDK_COMPONENTS=ALL)" ON)
option(CROSSLINK_BUILD_AUDIO "Build CrossLink Audio/MIDI/Grid SDK (when LANVID_SDK_COMPONENTS=ALL)" ON)

if(_SDK_COMP_UPPER STREQUAL "VIDEO")
  set(_ENABLE_LANVID    ON)
  set(_ENABLE_CROSSLINK OFF)
elseif(_SDK_COMP_UPPER STREQUAL "AUDIO")
  set(_ENABLE_LANVID    OFF)
  set(_ENABLE_CROSSLINK ON)
else()
  set(_ENABLE_LANVID    ${LANVID_BUILD_VIDEO})
  set(_ENABLE_CROSSLINK ${CROSSLINK_BUILD_AUDIO})
endif()

if(NOT _ENABLE_LANVID AND NOT _ENABLE_CROSSLINK)
  message(FATAL_ERROR "At least one protocol (LanVid VIDEO or CrossLink AUDIO) must be enabled.")
endif()

message(STATUS "SDK Components [${_SDK_COMP_UPPER}]: LanVid(Video v${LANVID_SDK_VERSION})=${_ENABLE_LANVID}, CrossLink(Audio v${CROSSLINK_SDK_VERSION})=${_ENABLE_CROSSLINK}")

# ---------------------------------------------------------------- Shared build options
option(LANVID_SDK_CORE_ONLY "Build pure C ABI SDK core without OS capture/file-source extras" OFF)
option(LANVID_BUILD_CHRONO_CONTROL "Build native Win32/Direct2D ChronoControl console on Windows" ON)
option(LANVID_ENABLE_AVX2   "Enable runtime-dispatched x86_64 AVX2 codec kernels (LanVid)" ON)
option(LANVID_ENABLE_SSE41  "Enable runtime-dispatched x86_64 SSE4.1/SSSE3 codec kernels (LanVid)" ON)
option(LANVID_ENABLE_NEON   "Enable ARM64/Apple Silicon NEON codec kernels (LanVid)" ON)
option(LANVID_BUILD_SHARED  "Build shared C ABI SDK libraries (DLL/.so/.dylib)" ON)
option(LANVID_BUILD_TESTS   "Build unit test suites for enabled SDK protocols" ON)
option(LANVID_ULLC_LAB      "Build isolated ULLC lab raw capture & paced HW replay harness" OFF)
set(_LV_DEFAULT_ULLC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../ullc-codec")
if(NOT EXISTS "${_LV_DEFAULT_ULLC_DIR}/CMakeLists.txt" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/_deps/ullc-codec/CMakeLists.txt")
  set(_LV_DEFAULT_ULLC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/_deps/ullc-codec")
endif()
set(ULLC_CODEC_DIR "${_LV_DEFAULT_ULLC_DIR}" CACHE PATH "Path to ullc-codec repository")
set(_LV_DEFAULT_ULLC_IOS_TX OFF)
if(APPLE AND EXISTS "${ULLC_CODEC_DIR}/CMakeLists.txt")
  set(_LV_DEFAULT_ULLC_IOS_TX ON)
endif()
option(LANVID_ULLC_IOS_TX   "Build Gate M6 Apple Metal live ULLC v12.2 transmitter C ABI (lanvid_ullc_ios)" ${_LV_DEFAULT_ULLC_IOS_TX})

# macOS: POSIX shared-memory name for LanVidVideoBus_v1 ("<group>/vbus1", <= 31 chars)
set(LANVID_MACOS_APP_GROUP "9SN7V4SC2S.lanvid" CACHE STRING
  "App Group of the LanVid macOS Camera Extension (<TEAM_ID>.lanvid)")

set(LV_IS_X86 FALSE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86|x86)$")
  set(LV_IS_X86 TRUE)
endif()

set(LV_IS_ARM64 FALSE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  set(LV_IS_ARM64 TRUE)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
  set(LV_IS_ARM64 TRUE)
  set(LV_IS_X86 FALSE)
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
  set(LV_IS_ARM64 FALSE)
  set(LV_IS_X86 TRUE)
endif()

# ---------------------------------------------------------------- Sovereign Audio Codecs
# 100% MIT sovereign integer IMA-ADPCM / PCM16 / PCM24 / Float32 (zero libopus / zero FFmpeg).

# ---------------------------------------------------------------- Protocol-neutral common primitives
# Compiled independently into each protocol library under isolated namespaces
# (lv_sys for LanVid, cl_sys for CrossLink) -> ZERO shared state and ZERO duplicate symbols.
set(COMMON_NET_SOURCES
  src/common/cpu_features.cpp
  src/common/rt_thread.cpp
  src/common/crc32c.cpp
  src/common/network_interfaces.cpp
)
if(WIN32)
  list(APPEND COMMON_NET_SOURCES src/common/udp_socket_win32.cpp)
else()
  list(APPEND COMMON_NET_SOURCES src/common/udp_socket_posix.cpp)
endif()

set(COMMON_RT_LIB "")
if(UNIX AND NOT APPLE AND NOT ANDROID)
  find_library(_RT_LIB rt)  # shm_open on glibc < 2.34
  if(_RT_LIB)
    set(COMMON_RT_LIB ${_RT_LIB})
  endif()
endif()

if(LANVID_BUILD_TESTS AND NOT LANVID_SDK_CORE_ONLY AND NOT ANDROID AND NOT IOS)
  enable_testing()
endif()

# ==============================================================================
# PROTOCOL 1: LanVid Video + Stereo Audio SDK (v${LANVID_SDK_VERSION})
# ==============================================================================
if(_ENABLE_LANVID)
  set(_LV_HAS_APPLE_ULLC_TX FALSE)
  if(APPLE AND LANVID_ULLC_IOS_TX AND EXISTS "${ULLC_CODEC_DIR}/CMakeLists.txt")
    set(_LV_HAS_APPLE_ULLC_TX TRUE)
    set(ULLC_BUILD_TESTS          OFF CACHE BOOL "" FORCE)
    set(ULLC_BUILD_LAB            OFF CACHE BOOL "" FORCE)
    set(ULLC_BUILD_GPU_BENCH      OFF CACHE BOOL "" FORCE)
    set(ULLC_BUILD_D3D11_RECEIVER OFF CACHE BOOL "" FORCE)
    add_subdirectory(
      "${ULLC_CODEC_DIR}"
      "${CMAKE_CURRENT_BINARY_DIR}/ullc_codec_build"
      EXCLUDE_FROM_ALL
    )
    add_library(lanvid_ullc_ios STATIC
      sdk/include/lanvid/ullc_ios_c_api.h
      src/lanvid/core/ullc_ios_c_api.cpp
    )
    set_target_properties(lanvid_ullc_ios PROPERTIES
      POSITION_INDEPENDENT_CODE ON
      CXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN ON
    )
    target_include_directories(lanvid_ullc_ios PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    )
    target_compile_definitions(lanvid_ullc_ios PRIVATE LANVID_HAS_IOS_ULLC_TX=1)
    target_link_libraries(lanvid_ullc_ios PUBLIC $<BUILD_INTERFACE:ullc_ios_tx>)
    lanvid_set_flags(lanvid_ullc_ios)
  endif()

  set(LV_CORE_SOURCES
    ${COMMON_NET_SOURCES}
    src/lanvid/common/image.cpp
    src/lanvid/codec/color.cpp
    src/lanvid/codec/dct.cpp
    src/lanvid/codec/quant.cpp
    src/lanvid/codec/huffman.cpp
    src/lanvid/codec/entropy.cpp
    src/lanvid/codec/slice_format.cpp
    src/lanvid/codec/slice_codec.cpp
    src/lanvid/codec/frame_codec.cpp
    src/lanvid/codec/video_codec_common.cpp
    src/lanvid/parallel/thread_pool.cpp
    src/lanvid/audio/stereo_audio_buffer.cpp
    src/lanvid/audio/noise_suppressor.cpp
    src/lanvid/audio/voice_dsp.cpp
    src/lanvid/audio/intercom_engine.cpp
    src/lanvid/net/packet.cpp
    src/lanvid/net/packetizer.cpp
    src/lanvid/net/assembler.cpp
    src/lanvid/net/adaptive_quality.cpp
    src/lanvid/net/video_sender.cpp
    src/lanvid/net/video_receiver.cpp
    src/lanvid/net/video_discovery.cpp
    src/lanvid/net/ullc_lvsp_control.cpp
    src/lanvid/video/video_bus.cpp
    src/lanvid/video/video_playout_buffer.cpp
    src/lanvid/video/iso_recorder.cpp
    src/lanvid/video/multicam_manager.cpp
    src/lanvid/core/lanvid_c_api.cpp
  )
  if(NOT _LV_HAS_APPLE_ULLC_TX)
    list(APPEND LV_CORE_SOURCES src/lanvid/core/ullc_ios_c_api.cpp)
  endif()

  if(NOT LANVID_SDK_CORE_ONLY)
    list(APPEND LV_CORE_SOURCES
      src/lanvid/sources/test_pattern.cpp
      src/lanvid/sources/file_source.cpp
    )
  endif()

  set(LV_PRIVATE_DEFS
    NET_COMMON_NS=lv_sys
    NET_COMMON_IMPORT_NS=lv
    NET_SIMD_ENV_VAR="LV_SIMD"
    LANVID_VERSION_MAJOR=${LANVID_SDK_VER_MAJOR}
    LANVID_VERSION_MINOR=${LANVID_SDK_VER_MINOR}
    LANVID_VERSION_PATCH=${LANVID_SDK_VER_PATCH}
    LANVID_VERSION_STRING="${LANVID_SDK_VERSION}"
  )
  if(APPLE AND NOT IOS)
    list(APPEND LV_PRIVATE_DEFS LANVID_VIDEO_BUS_NAME="${LANVID_MACOS_APP_GROUP}/vbus1")
  endif()
  if(LANVID_SDK_CORE_ONLY)
    list(APPEND LV_PRIVATE_DEFS LANVID_SDK_CORE_ONLY=1)
  endif()

  # Video SIMD translation units
  if(LV_IS_X86 AND LANVID_ENABLE_SSE41 AND NOT ANDROID AND NOT IOS)
    list(APPEND LV_CORE_SOURCES
      src/lanvid/codec/dct_sse41.cpp
      src/lanvid/codec/color_sse41.cpp
    )
    list(APPEND LV_PRIVATE_DEFS LV_HAVE_SSE41_TU=1)
    if(NOT MSVC)
      set_source_files_properties(
        src/lanvid/codec/dct_sse41.cpp
        src/lanvid/codec/color_sse41.cpp
        PROPERTIES COMPILE_OPTIONS "-msse4.1")
    endif()
  endif()

  if(LV_IS_X86 AND LANVID_ENABLE_AVX2 AND NOT ANDROID AND NOT IOS)
    list(APPEND LV_CORE_SOURCES
      src/lanvid/codec/dct_avx2.cpp
      src/lanvid/codec/color_avx2.cpp
    )
    list(APPEND LV_PRIVATE_DEFS LV_HAVE_AVX2_TU=1)
    if(MSVC)
      set_source_files_properties(
        src/lanvid/codec/dct_avx2.cpp
        src/lanvid/codec/color_avx2.cpp
        PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    else()
      set_source_files_properties(
        src/lanvid/codec/dct_avx2.cpp
        src/lanvid/codec/color_avx2.cpp
        PROPERTIES COMPILE_OPTIONS "-mavx2")
    endif()
  endif()

  if(LV_IS_ARM64 AND LANVID_ENABLE_NEON)
    list(APPEND LV_CORE_SOURCES
      src/lanvid/codec/dct_neon.cpp
      src/lanvid/codec/color_neon.cpp
    )
    list(APPEND LV_PRIVATE_DEFS LV_HAVE_NEON_TU=1)
    if(NOT MSVC AND NOT APPLE)
      set_source_files_properties(
        src/lanvid/codec/dct_neon.cpp
        src/lanvid/codec/color_neon.cpp
        PROPERTIES COMPILE_OPTIONS "-march=armv8-a+simd")
    endif()
  endif()

  # LanVid platform video/HW codec libs (ZERO CoreAudio / CoreMIDI!)
  set(LV_PLATFORM_LIBS Threads::Threads)
  set(LANVID_PKGCONFIG_PRIVATE_LIBS "-lpthread")
  if(COMMON_RT_LIB)
    list(APPEND LV_PLATFORM_LIBS ${COMMON_RT_LIB})
    string(APPEND LANVID_PKGCONFIG_PRIVATE_LIBS " -lrt")
  endif()
  set(LV_PLATFORM_INCLUDES "")

  if(WIN32)
    list(APPEND LV_CORE_SOURCES src/lanvid/codec/hw_codec_win32.cpp)
    list(APPEND LV_PLATFORM_LIBS ws2_32 iphlpapi ole32 oleaut32 uuid d3d11 dxgi mf mfplat mfuuid winmm avrt)
    set(LANVID_PKGCONFIG_PRIVATE_LIBS "-lws2_32 -liphlpapi -lole32 -loleaut32 -luuid -ld3d11 -ldxgi -lmf -lmfplat -lmfuuid -lwinmm -lavrt")
    if(NOT LANVID_SDK_CORE_ONLY)
      list(APPEND LV_CORE_SOURCES
        src/lanvid/platform/screen_capture_win32.cpp
        src/lanvid/platform/camera_capture_win32.cpp
        src/lanvid/platform/audio_capture_win32.cpp
        src/lanvid/platform/audio_playback_win32.cpp
      )
      list(APPEND LV_PLATFORM_LIBS gdi32 user32 mmdevapi mfreadwrite)
    endif()
  else()
    if(APPLE)
      list(APPEND LV_CORE_SOURCES src/lanvid/codec/hw_codec_apple.mm)
      list(APPEND LV_PLATFORM_LIBS
        "-framework VideoToolbox"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework CoreFoundation"
      )
      set(LANVID_PKGCONFIG_PRIVATE_LIBS "-lpthread -framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework CoreFoundation")
      if(NOT IOS)
        list(APPEND LV_PLATFORM_LIBS "-framework SystemConfiguration")
        string(APPEND LANVID_PKGCONFIG_PRIVATE_LIBS " -framework SystemConfiguration")
      endif()
    elseif(ANDROID)
      list(APPEND LV_CORE_SOURCES src/lanvid/codec/hw_codec_android.cpp)
      list(APPEND LV_PLATFORM_LIBS log mediandk)
    else()
      list(APPEND LV_CORE_SOURCES src/lanvid/codec/hw_codec_linux.cpp)
      message(STATUS "lanvid: Linux native V4L2 M2M probe + sovereign DCT active (zero FFmpeg)")
    endif()
    if(NOT LANVID_SDK_CORE_ONLY)
      list(APPEND LV_CORE_SOURCES src/lanvid/platform/platform_stubs_unix.cpp)
    endif()
  endif()

  # Non-Windows: compile the core ONCE (PIC + hidden visibility) and reuse the objects for both the
  # static and the shared library (LV_API symbols are default-visible regardless). This halves
  # SDK build time and makes the static archive PIC (linkable into plugins / shared libraries).
  # Windows keeps two compiles because __declspec(dllexport) changes the object code.
  set(_LV_LIB_SOURCES ${LV_CORE_SOURCES})
  if(LANVID_BUILD_SHARED AND NOT WIN32)
    add_library(lanvid_core_objs OBJECT ${LV_CORE_SOURCES})
    set_target_properties(lanvid_core_objs PROPERTIES
      POSITION_INDEPENDENT_CODE ON
      CXX_VISIBILITY_PRESET hidden
      OBJCXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN ON
    )
    target_include_directories(lanvid_core_objs PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
      ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/include
      ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${LV_PLATFORM_INCLUDES}
    )
    target_compile_definitions(lanvid_core_objs PRIVATE ${LV_PRIVATE_DEFS})
    target_link_libraries(lanvid_core_objs PRIVATE ${LV_PLATFORM_LIBS})
    lanvid_set_flags(lanvid_core_objs)
    set(_LV_LIB_SOURCES $<TARGET_OBJECTS:lanvid_core_objs>)
  endif()

  # Static LanVid core
  add_library(lanvid_core STATIC ${_LV_LIB_SOURCES})
  add_library(LanVidSDK::VideoStatic ALIAS lanvid_core)
  set_target_properties(lanvid_core PROPERTIES EXPORT_NAME "VideoStatic")
  target_include_directories(lanvid_core
    PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${LV_PLATFORM_INCLUDES}
  )
  target_compile_definitions(lanvid_core PRIVATE ${LV_PRIVATE_DEFS})
  target_link_libraries(lanvid_core PUBLIC
    ${LV_PLATFORM_LIBS}
    $<$<BOOL:${_LV_HAS_APPLE_ULLC_TX}>:$<BUILD_INTERFACE:lanvid_ullc_ios>>
  )
  lanvid_set_flags(lanvid_core)

  # Shared LanVid C ABI SDK library (DLL/.so/.dylib)
  if(LANVID_BUILD_SHARED)
    add_library(lanvid_core_shared SHARED ${_LV_LIB_SOURCES})
    add_library(LanVidSDK::Video ALIAS lanvid_core_shared)
    set_target_properties(lanvid_core_shared PROPERTIES
      OUTPUT_NAME "lanvid_core"
      EXPORT_NAME "Video"
      VERSION ${LANVID_SDK_VERSION}
      SOVERSION ${LANVID_SDK_VER_MAJOR}
      CXX_VISIBILITY_PRESET hidden
      OBJCXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN ON
    )
    if(UNIX AND NOT APPLE)
      target_link_options(lanvid_core_shared PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
    if(WIN32)
      set_target_properties(lanvid_core_shared PROPERTIES ARCHIVE_OUTPUT_NAME "lanvid_core_dll")
    endif()
    target_include_directories(lanvid_core_shared
      PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${LV_PLATFORM_INCLUDES}
    )
    target_compile_definitions(lanvid_core_shared
      PRIVATE LANVID_BUILD_SHARED ${LV_PRIVATE_DEFS}
      INTERFACE LANVID_USE_SHARED=1
    )
    target_link_libraries(lanvid_core_shared PRIVATE
      ${LV_PLATFORM_LIBS}
      $<$<BOOL:${_LV_HAS_APPLE_ULLC_TX}>:$<BUILD_INTERFACE:lanvid_ullc_ios>>
    )
    lanvid_set_flags(lanvid_core_shared)
  endif()

  # LanVid unit tests
  if(LANVID_BUILD_TESTS AND NOT LANVID_SDK_CORE_ONLY AND NOT ANDROID AND NOT IOS
     AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_main.cpp")
    add_executable(lanvid_tests
      tests/lanvid/test_main.cpp
      tests/lanvid/test_dct.cpp
      tests/lanvid/test_huffman.cpp
      tests/lanvid/test_codec_roundtrip.cpp
      tests/lanvid/test_video_codecs.cpp
      tests/lanvid/test_parallel.cpp
      tests/lanvid/test_packet.cpp
      tests/lanvid/test_assembler.cpp
      tests/lanvid/test_fec.cpp
      tests/lanvid/test_audio.cpp
      tests/lanvid/test_multicam_iso_vcam.cpp
      tests/lanvid/test_c_api.cpp
      tests/lanvid/test_ullc_lvsp.cpp
    )
    target_include_directories(lanvid_tests PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/tests
      ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
      ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(lanvid_tests PRIVATE
      NET_COMMON_NS=lv_sys
      NET_COMMON_IMPORT_NS=lv
      LV_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(lanvid_tests PRIVATE lanvid_core)
    lanvid_set_flags(lanvid_tests)
    add_test(NAME lanvid_tests COMMAND lanvid_tests WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_multistream_9slots_same_ip_and_threads.cpp")
      add_executable(test_multistream_9slots_same_ip_and_threads
        tests/lanvid/test_multistream_9slots_same_ip_and_threads.cpp
      )
      target_include_directories(test_multistream_9slots_same_ip_and_threads PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
      )
      target_compile_definitions(test_multistream_9slots_same_ip_and_threads PRIVATE
        NET_COMMON_NS=lv_sys
        NET_COMMON_IMPORT_NS=lv
      )
      target_link_libraries(test_multistream_9slots_same_ip_and_threads PRIVATE lanvid_core)
      lanvid_set_flags(test_multistream_9slots_same_ip_and_threads)
      add_test(NAME test_multistream_9slots_same_ip_and_threads
               COMMAND test_multistream_9slots_same_ip_and_threads
               WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_arch02cd_dct_tally_diag.cpp")
      add_executable(test_arch02cd_dct_tally_diag
        tests/lanvid/test_arch02cd_dct_tally_diag.cpp
      )
      target_include_directories(test_arch02cd_dct_tally_diag PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
      )
      target_compile_definitions(test_arch02cd_dct_tally_diag PRIVATE
        NET_COMMON_NS=lv_sys
        NET_COMMON_IMPORT_NS=lv
      )
      target_link_libraries(test_arch02cd_dct_tally_diag PRIVATE lanvid_core)
      lanvid_set_flags(test_arch02cd_dct_tally_diag)
      add_test(NAME test_arch02cd_dct_tally_diag
               COMMAND test_arch02cd_dct_tally_diag
               WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_arch03_lvsp_micro_arq_and_hevc.cpp")
      add_executable(test_arch03_lvsp_micro_arq_and_hevc
        tests/lanvid/test_arch03_lvsp_micro_arq_and_hevc.cpp
      )
      target_include_directories(test_arch03_lvsp_micro_arq_and_hevc PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
      )
      target_compile_definitions(test_arch03_lvsp_micro_arq_and_hevc PRIVATE
        NET_COMMON_NS=lv_sys
        NET_COMMON_IMPORT_NS=lv
      )
      target_link_libraries(test_arch03_lvsp_micro_arq_and_hevc PRIVATE lanvid_core)
      lanvid_set_flags(test_arch03_lvsp_micro_arq_and_hevc)
      add_test(NAME test_arch03_lvsp_micro_arq_and_hevc
               COMMAND test_arch03_lvsp_micro_arq_and_hevc
               WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_arch04a_sse41_dct_color_turbo.cpp")
      add_executable(test_arch04a_sse41_dct_color_turbo
        tests/lanvid/test_arch04a_sse41_dct_color_turbo.cpp
      )
      target_include_directories(test_arch04a_sse41_dct_color_turbo PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
      )
      target_compile_definitions(test_arch04a_sse41_dct_color_turbo PRIVATE
        NET_COMMON_NS=lv_sys
        NET_COMMON_IMPORT_NS=lv
      )
      target_link_libraries(test_arch04a_sse41_dct_color_turbo PRIVATE lanvid_core)
      lanvid_set_flags(test_arch04a_sse41_dct_color_turbo)
      add_test(NAME test_arch04a_sse41_dct_color_turbo
               COMMAND test_arch04a_sse41_dct_color_turbo
               WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_fs_utf8_cyrillic.cpp")
      add_executable(test_fs_utf8_cyrillic
        tests/lanvid/test_fs_utf8_cyrillic.cpp
      )
      target_include_directories(test_fs_utf8_cyrillic PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
      )
      if(WIN32)
        target_link_libraries(test_fs_utf8_cyrillic PRIVATE shell32 ole32)
      endif()
      lanvid_set_flags(test_fs_utf8_cyrillic)
      add_test(NAME test_fs_utf8_cyrillic
               COMMAND test_fs_utf8_cyrillic
               WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()
  endif()

  # Isolated ULLC Lab target (raw 1080p60 capture + paced HW replay harness, disabled by default)
  if(LANVID_ULLC_LAB)
    set(LV_ULLC_LAB_SOURCES
      sdk/include/lanvid/ullc_lab_c_api.h
      src/lanvid/lab/ullc_hw_replay.hpp
      src/lanvid/lab/ullc_capture.hpp
      src/lanvid/lab/ullc_lab_c_api.cpp
    )
    set(LV_ULLC_LAB_LIBS Threads::Threads)
    if(APPLE)
      list(APPEND LV_ULLC_LAB_SOURCES
        src/lanvid/lab/ullc_hw_replay_apple.hpp
        src/lanvid/lab/ullc_hw_replay_apple.mm
        src/lanvid/lab/ullc_capture_apple.mm
      )
      list(APPEND LV_ULLC_LAB_LIBS
        "-framework VideoToolbox"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework CoreFoundation"
        "-framework Foundation"
      )
    elseif(ANDROID)
      list(APPEND LV_ULLC_LAB_SOURCES
        src/lanvid/lab/ullc_hw_replay_android.hpp
        src/lanvid/lab/ullc_hw_replay_android.cpp
        src/lanvid/lab/ullc_capture_android.cpp
      )
      list(APPEND LV_ULLC_LAB_LIBS log mediandk android)
    endif()

    add_library(lanvid_ullc_lab STATIC ${LV_ULLC_LAB_SOURCES})
    set_target_properties(lanvid_ullc_lab PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(lanvid_ullc_lab PUBLIC
      ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
      ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
      ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(lanvid_ullc_lab PUBLIC ${LV_ULLC_LAB_LIBS})
    lanvid_set_flags(lanvid_ullc_lab)

    if(LANVID_BUILD_TESTS AND NOT ANDROID AND NOT IOS
       AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lanvid/test_ullc_hw_replay.cpp")
      add_executable(ullc_lab_tests tests/lanvid/test_ullc_hw_replay.cpp)
      target_include_directories(ullc_lab_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lanvid
        ${CMAKE_CURRENT_SOURCE_DIR}/src
      )
      target_link_libraries(ullc_lab_tests PRIVATE lanvid_ullc_lab)
      lanvid_set_flags(ullc_lab_tests)
      add_test(NAME ullc_lab_tests COMMAND ullc_lab_tests WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    endif()
  endif()

  # Sovereign Diagnostics Flight Recorder CLI Inspector (`lvdiag_inspect`)
  if(NOT ANDROID AND NOT IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/lvdiag_inspect.cpp")
    add_executable(lvdiag_inspect tools/lvdiag_inspect.cpp)
    target_include_directories(lvdiag_inspect PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(MSVC)
      target_compile_options(lvdiag_inspect PRIVATE /W4 /WX)
    else()
      target_compile_options(lvdiag_inspect PRIVATE -Wall -Wextra -Werror)
    endif()
    install(TARGETS lvdiag_inspect
      COMPONENT lanvid
      RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
  endif()

  # LanVid CMake Install & pkg-config (COMPONENT lanvid)
  if(NOT ANDROID AND NOT IOS)
    set(LV_INSTALL_TARGETS lanvid_core)
    if(TARGET lanvid_core_shared)
      list(APPEND LV_INSTALL_TARGETS lanvid_core_shared)
    endif()

    install(TARGETS ${LV_INSTALL_TARGETS}
      EXPORT LanVidSDKTargets
      COMPONENT lanvid
      RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
      LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
      ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )

    install(DIRECTORY sdk/include/lanvid
      DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
      COMPONENT lanvid
    )
    install(FILES sdk/cpp/lanvid.hpp
      DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lanvid
      COMPONENT lanvid
    )

    install(EXPORT LanVidSDKTargets
      FILE LanVidSDKTargets.cmake
      NAMESPACE LanVidSDK::
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LanVidSDK
      COMPONENT lanvid
    )

    configure_package_config_file(
      sdk/cmake/LanVidSDKConfig.cmake.in
      "${CMAKE_CURRENT_BINARY_DIR}/LanVidSDKConfig.cmake"
      INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LanVidSDK
    )
    write_basic_package_version_file(
      "${CMAKE_CURRENT_BINARY_DIR}/LanVidSDKConfigVersion.cmake"
      VERSION ${LANVID_SDK_VERSION}
      COMPATIBILITY SameMajorVersion
    )
    install(FILES
      "${CMAKE_CURRENT_BINARY_DIR}/LanVidSDKConfig.cmake"
      "${CMAKE_CURRENT_BINARY_DIR}/LanVidSDKConfigVersion.cmake"
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LanVidSDK
      COMPONENT lanvid
    )

    configure_file(
      sdk/cmake/lanvid-sdk.pc.in
      "${CMAKE_CURRENT_BINARY_DIR}/lanvid-sdk.pc"
      @ONLY
    )
    install(FILES
      "${CMAKE_CURRENT_BINARY_DIR}/lanvid-sdk.pc"
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
      COMPONENT lanvid
    )
  endif()
endif() # _ENABLE_LANVID

# ==============================================================================
# PROTOCOL 2: CrossLink Audio / MIDI / Grid SDK (v1.0.0)
# ==============================================================================
if(_ENABLE_CROSSLINK)
  set(CL_CORE_SOURCES
    ${COMMON_NET_SOURCES}
    src/crosslink/net/packet.cpp
    src/crosslink/net/audio_sender.cpp
    src/crosslink/net/audio_receiver.cpp
    src/crosslink/net/audio_discovery.cpp
    src/crosslink/audio/master_clock.cpp
    src/crosslink/audio/audio_sync_matrix.cpp
    src/crosslink/audio/audio_tx.cpp
    src/crosslink/audio/audio_rx.cpp
    src/crosslink/audio/channel_patchbay.cpp
    src/crosslink/audio/multi_device_matrix.cpp
    src/crosslink/audio/personal_monitor_bus.cpp
    src/crosslink/midi/midi_sync_engine.cpp
    src/crosslink/midi/midi_dejitter_queue.cpp
    src/crosslink/midi/midi_device_manager.cpp
    src/crosslink/grid/l2_protocol.cpp
    src/crosslink/grid/l2_transport.cpp
    src/crosslink/grid/grid_node.cpp
    src/crosslink/grid/dsp_server.cpp
    src/crosslink/core/crosslink_c_api.cpp
  )

  set(CL_PRIVATE_DEFS
    NET_COMMON_NS=cl_sys
    NET_COMMON_IMPORT_NS=cl
    NET_SIMD_ENV_VAR="CL_SIMD"
    CROSSLINK_VERSION_MAJOR=${CROSSLINK_SDK_VER_MAJOR}
    CROSSLINK_VERSION_MINOR=${CROSSLINK_SDK_VER_MINOR}
    CROSSLINK_VERSION_PATCH=${CROSSLINK_SDK_VER_PATCH}
    CROSSLINK_VERSION_STRING="${CROSSLINK_SDK_VERSION}"
  )

  # Desktop-only: CrossLinkAudioBus_v1 shared-memory virtual device bridge
  if(NOT ANDROID AND NOT IOS)
    list(APPEND CL_CORE_SOURCES
      src/crosslink/audio/shm_audio_bridge.cpp
      src/crosslink/audio/shm_audio_host.cpp
    )
    list(APPEND CL_PRIVATE_DEFS CL_HAVE_SHM_BUS=1)
  endif()

  # CrossLink platform audio/MIDI libs (ZERO VideoToolbox / CoreVideo / D3D11 / MediaFoundation / FFmpeg!)
  set(CL_PLATFORM_LIBS Threads::Threads)
  set(CROSSLINK_PKGCONFIG_PRIVATE_LIBS "-lpthread")
  if(COMMON_RT_LIB)
    list(APPEND CL_PLATFORM_LIBS ${COMMON_RT_LIB})
    string(APPEND CROSSLINK_PKGCONFIG_PRIVATE_LIBS " -lrt")
  endif()

  if(WIN32)
    list(APPEND CL_CORE_SOURCES src/crosslink/midi/virtual_midi_win.cpp)
    list(APPEND CL_PLATFORM_LIBS ws2_32 iphlpapi ole32 uuid winmm avrt mmdevapi)
    set(CROSSLINK_PKGCONFIG_PRIVATE_LIBS "-lws2_32 -liphlpapi -lole32 -luuid -lwinmm -lavrt -lmmdevapi")
  elseif(APPLE)
    list(APPEND CL_CORE_SOURCES src/crosslink/midi/virtual_midi_mac.mm)
    list(APPEND CL_PLATFORM_LIBS
      "-framework CoreMIDI"
      "-framework CoreFoundation"
    )
    set(CROSSLINK_PKGCONFIG_PRIVATE_LIBS "-lpthread -framework CoreMIDI -framework CoreFoundation")
    if(NOT IOS)
      list(APPEND CL_PLATFORM_LIBS "-framework CoreAudio" "-framework SystemConfiguration")
      string(APPEND CROSSLINK_PKGCONFIG_PRIVATE_LIBS " -framework CoreAudio -framework SystemConfiguration")
    endif()
  elseif(ANDROID)
    list(APPEND CL_CORE_SOURCES src/crosslink/midi/virtual_midi_stub.cpp)
    list(APPEND CL_PLATFORM_LIBS log)
  else()
    list(APPEND CL_CORE_SOURCES src/crosslink/midi/virtual_midi_stub.cpp)
  endif()

  # Non-Windows: compile the core ONCE (PIC + hidden visibility) and reuse the objects for both the
  # static and the shared library (CL_API symbols are default-visible regardless). This halves
  # SDK build time and makes the static archive PIC (linkable into plugins / shared libraries).
  # Windows keeps two compiles because __declspec(dllexport) changes the object code.
  set(_CL_LIB_SOURCES ${CL_CORE_SOURCES})
  if(LANVID_BUILD_SHARED AND NOT WIN32)
    add_library(crosslink_core_objs OBJECT ${CL_CORE_SOURCES})
    set_target_properties(crosslink_core_objs PROPERTIES
      POSITION_INDEPENDENT_CODE ON
      CXX_VISIBILITY_PRESET hidden
      OBJCXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN ON
    )
    target_include_directories(crosslink_core_objs PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include
      ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp
      ${CMAKE_CURRENT_SOURCE_DIR}/src/crosslink
      ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(crosslink_core_objs PRIVATE ${CL_PRIVATE_DEFS})
    target_link_libraries(crosslink_core_objs PRIVATE ${CL_PLATFORM_LIBS})
    lanvid_set_flags(crosslink_core_objs)
    set(_CL_LIB_SOURCES $<TARGET_OBJECTS:crosslink_core_objs>)
  endif()

  # Static CrossLink core
  add_library(crosslink_core STATIC ${_CL_LIB_SOURCES})
  add_library(CrossLinkSDK::AudioStatic ALIAS crosslink_core)
  set_target_properties(crosslink_core PROPERTIES EXPORT_NAME "AudioStatic")
  target_include_directories(crosslink_core
    PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/crosslink
      ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  target_compile_definitions(crosslink_core PRIVATE ${CL_PRIVATE_DEFS})
  target_link_libraries(crosslink_core PUBLIC ${CL_PLATFORM_LIBS})
  lanvid_set_flags(crosslink_core)

  # Shared CrossLink C ABI SDK library (DLL/.so/.dylib)
  if(LANVID_BUILD_SHARED)
    add_library(crosslink_core_shared SHARED ${_CL_LIB_SOURCES})
    add_library(CrossLinkSDK::Audio ALIAS crosslink_core_shared)
    set_target_properties(crosslink_core_shared PROPERTIES
      OUTPUT_NAME "crosslink_core"
      EXPORT_NAME "Audio"
      VERSION ${CROSSLINK_SDK_VERSION}
      SOVERSION ${CROSSLINK_SDK_VER_MAJOR}
      CXX_VISIBILITY_PRESET hidden
      OBJCXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN ON
    )
    if(UNIX AND NOT APPLE)
      target_link_options(crosslink_core_shared PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
    if(WIN32)
      set_target_properties(crosslink_core_shared PROPERTIES ARCHIVE_OUTPUT_NAME "crosslink_core_dll")
    endif()
    target_include_directories(crosslink_core_shared
      PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/cpp>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/crosslink
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(crosslink_core_shared
      PRIVATE CROSSLINK_BUILD_SHARED ${CL_PRIVATE_DEFS}
      INTERFACE CROSSLINK_USE_SHARED=1
    )
    target_link_libraries(crosslink_core_shared PRIVATE ${CL_PLATFORM_LIBS})
    lanvid_set_flags(crosslink_core_shared)
  endif()

  # CrossLink unit tests
  if(LANVID_BUILD_TESTS AND NOT LANVID_SDK_CORE_ONLY AND NOT ANDROID AND NOT IOS
     AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/crosslink/test_main.cpp")
    add_executable(crosslink_tests
      tests/crosslink/test_main.cpp
      tests/crosslink/test_packet_crosslink.cpp
      tests/crosslink/test_audio_64ch.cpp
      tests/crosslink/test_audio_duplex.cpp
      tests/crosslink/test_audio_restart_safety.cpp
      tests/crosslink/test_latency_mode.cpp
      tests/crosslink/test_rate_integrity.cpp
      tests/crosslink/test_shm_audio_bus.cpp
      tests/crosslink/test_multi_device_matrix.cpp
      tests/crosslink/test_coreaudio_matrix.cpp
      tests/crosslink/test_coremidi_ports.cpp
      tests/crosslink/test_midi_sync.cpp
      tests/crosslink/test_udp_e2e_audio_midi.cpp
      tests/crosslink/test_network_interfaces.cpp
      tests/crosslink/test_crosslink_grid_l2.cpp
      tests/crosslink/test_crosslink_c_api.cpp
    )
    target_include_directories(crosslink_tests PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/tests
      ${CMAKE_CURRENT_SOURCE_DIR}/src/crosslink
      ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(crosslink_tests PRIVATE
      NET_COMMON_NS=cl_sys
      NET_COMMON_IMPORT_NS=cl
      CL_HAVE_SHM_BUS=1
      CL_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(crosslink_tests PRIVATE crosslink_core)
    lanvid_set_flags(crosslink_tests)
    add_test(NAME crosslink_tests COMMAND crosslink_tests WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
  endif()

  # CrossLink CMake Install & pkg-config (COMPONENT crosslink)
  if(NOT ANDROID AND NOT IOS)
    set(CL_INSTALL_TARGETS crosslink_core)
    if(TARGET crosslink_core_shared)
      list(APPEND CL_INSTALL_TARGETS crosslink_core_shared)
    endif()

    install(TARGETS ${CL_INSTALL_TARGETS}
      EXPORT CrossLinkSDKTargets
      COMPONENT crosslink
      RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
      LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
      ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )

    install(DIRECTORY sdk/include/crosslink
      DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
      COMPONENT crosslink
    )
    install(FILES sdk/cpp/crosslink.hpp
      DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/crosslink
      COMPONENT crosslink
    )

    install(EXPORT CrossLinkSDKTargets
      FILE CrossLinkSDKTargets.cmake
      NAMESPACE CrossLinkSDK::
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CrossLinkSDK
      COMPONENT crosslink
    )

    configure_package_config_file(
      sdk/cmake/CrossLinkSDKConfig.cmake.in
      "${CMAKE_CURRENT_BINARY_DIR}/CrossLinkSDKConfig.cmake"
      INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CrossLinkSDK
    )
    write_basic_package_version_file(
      "${CMAKE_CURRENT_BINARY_DIR}/CrossLinkSDKConfigVersion.cmake"
      VERSION ${CROSSLINK_SDK_VERSION}
      COMPATIBILITY SameMajorVersion
    )
    install(FILES
      "${CMAKE_CURRENT_BINARY_DIR}/CrossLinkSDKConfig.cmake"
      "${CMAKE_CURRENT_BINARY_DIR}/CrossLinkSDKConfigVersion.cmake"
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CrossLinkSDK
      COMPONENT crosslink
    )

    configure_file(
      sdk/cmake/crosslink-sdk.pc.in
      "${CMAKE_CURRENT_BINARY_DIR}/crosslink-sdk.pc"
      @ONLY
    )
    install(FILES
      "${CMAKE_CURRENT_BINARY_DIR}/crosslink-sdk.pc"
      DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
      COMPONENT crosslink
    )
  endif()
endif() # _ENABLE_CROSSLINK

# ==============================================================================
# DESKTOP CONSOLE: ChronoControl (Sovereign Win32 + Direct2D Xeon Controller)
# ==============================================================================
if(WIN32 AND LANVID_BUILD_CHRONO_CONTROL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/chrono_control/CMakeLists.txt")
  add_subdirectory(apps/chrono_control)
endif()

