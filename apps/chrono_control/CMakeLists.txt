# ChronoControl — Native Sovereign Win32 + Direct2D Desktop Console for ChronoOS (Xeon)
# 100% MIT C++20, Zero Third-Party UI/JSON Libraries, Zero /arch:AVX2 (SSE4.2 lowspec safe).

add_library(chrono_control_lib STATIC
  cfx_catalog.hpp
  chrono_api_client.hpp
  chrono_api_client.cpp
  remote_pfl_audio.hpp
  remote_pfl_audio.cpp
  chrono_control_state.hpp
  chrono_control_state.cpp
)

target_include_directories(chrono_control_lib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/sdk/include
)
lanvid_set_flags(chrono_control_lib)

if(WIN32)
  target_link_libraries(chrono_control_lib PUBLIC
    ws2_32
    ole32
    shell32
    mmdevapi
    avrt
  )

  add_executable(ChronoControl WIN32
    chrono_control_win32.cpp
    app_icon.rc
  )
  target_include_directories(ChronoControl PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/sdk/include
  )
  target_link_libraries(ChronoControl PRIVATE
    chrono_control_lib
    d2d1
    dwrite
    dwmapi
    shcore
    comdlg32
    user32
    gdi32
  )
  lanvid_set_flags(ChronoControl)

  install(TARGETS ChronoControl
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT apps
  )
endif()

if(LANVID_BUILD_TESTS AND NOT ANDROID AND NOT IOS)
  add_executable(chrono_control_tests
    test_chrono_control.cpp
  )
  target_include_directories(chrono_control_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/sdk/include
  )
  target_link_libraries(chrono_control_tests PRIVATE chrono_control_lib)
  lanvid_set_flags(chrono_control_tests)
  add_test(NAME chrono_control_tests COMMAND chrono_control_tests WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
endif()
