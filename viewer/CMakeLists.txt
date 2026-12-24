# The Windows viewer. Added by windows/CMakeLists.txt so that it shares the host's compiler settings.
add_library(viewer_core STATIC
  core/Address.cpp
  core/Bits.cpp
  core/H264.cpp
  core/Hevc.cpp
  core/Keys.cpp
)
target_include_directories(viewer_core PUBLIC core)
target_compile_options(viewer_core PUBLIC /utf-8)

add_library(viewer_windows STATIC
  windows/Decoder.cpp
  windows/Presenter.cpp
)
target_compile_definitions(viewer_windows PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(viewer_windows PUBLIC viewer_core d3d11 dxgi dxguid)

if(OPTIREMOTE_VIEWER_BENCH)
  add_executable(displaybench bench/displaybench.cpp)
  target_link_libraries(displaybench PRIVATE viewer_windows media winmm user32 gdi32 powrprof)
endif()

if(TAILREMOTE_BUILD_TESTS)
  tailrtc_add_viewer_test(test_viewer)
  add_executable(test_viewer_core tests/test_viewer_core.cpp)
  target_link_libraries(test_viewer_core PRIVATE viewer_core)
  add_test(NAME test_viewer_core COMMAND test_viewer_core)
endif()
