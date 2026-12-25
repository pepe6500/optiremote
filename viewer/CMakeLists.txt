# The Windows viewer. Added by windows/CMakeLists.txt so that it shares the host's compiler settings.
add_library(viewer_core STATIC
  core/Address.cpp
  core/Bits.cpp
  core/ClipboardLink.cpp
  core/H264.cpp
  core/Hevc.cpp
  core/Keys.cpp
  core/RecentHosts.cpp
  core/Settings.cpp
  core/Sound.cpp
  core/Wake.cpp
  ../windows/host/I18n.cpp
  ../windows/host/WakeOnLAN.cpp
  ../windows/host/json/Json.cpp
)
set_source_files_properties(../windows/host/WakeOnLAN.cpp PROPERTIES COMPILE_DEFINITIONS TV_WOL_NO_PEERS)
target_link_libraries(viewer_core PUBLIC ws2_32 iphlpapi)
target_include_directories(viewer_core PUBLIC core ../windows/host)
target_include_directories(viewer_core PRIVATE ../windows/host/json)
target_compile_options(viewer_core PUBLIC /utf-8)

add_library(viewer_windows STATIC
  windows/Decoder.cpp
  windows/HostClient.cpp
  windows/Input.cpp
  windows/KeyboardHook.cpp
  windows/Menu.cpp
  windows/OpusDecoder.cpp
  windows/Presenter.cpp
  windows/SignIn.cpp
  windows/SoundPlayer.cpp
  windows/Stream.cpp
  windows/Update.cpp
  windows/WindowsClipboard.cpp
  ../windows/host/HttpClient.cpp
  ../windows/host/updater/SignedUpdate.cpp
  ../windows/host/updater/UpdateTrust.cpp
)
target_include_directories(viewer_windows PRIVATE ../windows/host/json)
target_compile_definitions(viewer_windows PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(viewer_windows PUBLIC viewer_core tailrtc_viewer avrt bcrypt d3d11 dxgi dxguid mfuuid winhttp crypt32 ole32 shell32 user32 normaliz version)

add_executable(OptiRemoteViewer WIN32 windows/Main.cpp ../windows/Packaging/Icon.rc)
# Its DLLs come from System32 only, never from beside it: it may be started with administrator rights to update itself.
target_link_options(OptiRemoteViewer PRIVATE /DEPENDENTLOADFLAG:0x800)
target_link_libraries(OptiRemoteViewer PRIVATE viewer_windows bcrypt gdi32 imm32 ole32 shell32 winmm)
tv_add_version_rc(OptiRemoteViewer "OptiRemote Viewer" "OptiRemoteViewer" "OptiRemoteViewer.exe")

if(OPTIREMOTE_VIEWER_BENCH)
  add_executable(hooktest bench/hooktest.cpp)
  target_link_libraries(hooktest PRIVATE viewer_windows gdi32 powrprof)
  add_executable(viewerbench bench/viewerbench.cpp)
  target_link_libraries(viewerbench PRIVATE viewer_windows dwmapi ole32 powrprof winmm)
  add_executable(displaybench bench/displaybench.cpp)
  target_link_libraries(displaybench PRIVATE viewer_windows media dwmapi winmm user32 gdi32 powrprof)
endif()

if(TAILREMOTE_BUILD_TESTS)
  tailrtc_add_viewer_test(test_viewer)
  tailrtc_add_viewer_test(test_port_range)
  add_executable(test_viewer_core tests/test_viewer_core.cpp)
  target_link_libraries(test_viewer_core PRIVATE viewer_core)
  add_test(NAME test_viewer_core COMMAND test_viewer_core)
  add_executable(test_viewer_sound tests/test_viewer_sound.cpp ../shared/TailOpus.c)
  set_target_properties(test_viewer_sound PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
  target_include_directories(test_viewer_sound PRIVATE windows ../shared)
  target_link_libraries(test_viewer_sound PRIVATE viewer_windows)
  add_test(NAME test_viewer_sound COMMAND test_viewer_sound)
  # Links the host itself, whose login code it talks to, so it takes the client's sources instead of viewer_windows.
  add_executable(test_host_client tests/test_host_client.cpp windows/HostClient.cpp windows/SignIn.cpp core/Address.cpp core/Wake.cpp)
  target_link_libraries(test_host_client PRIVATE host winhttp crypt32 normaliz)
  add_test(NAME test_host_client COMMAND test_host_client)
  add_executable(test_viewer_update tests/test_viewer_update.cpp windows/Update.cpp)
  target_link_libraries(test_viewer_update PRIVATE host)
  add_test(NAME test_viewer_update COMMAND test_viewer_update)
endif()
