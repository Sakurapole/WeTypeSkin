cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
endif()
project(WeTypeSkin LANGUAGES CXX)

enable_testing()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Keep all runtime artifacts in the directory documented by QUICK_START.md.
# Multi-config generators (Visual Studio) need per-configuration overrides.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
foreach(OUTPUT_CONFIG Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${OUTPUT_CONFIG}" OUTPUT_CONFIG_UPPER)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${OUTPUT_CONFIG_UPPER} "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${OUTPUT_CONFIG_UPPER} "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${OUTPUT_CONFIG_UPPER} "${CMAKE_BINARY_DIR}/bin")
endforeach()

add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
    add_compile_options(/utf-8 /W3 /EHsc)
    # The installer ships only the manager and hook, including on clean ARM64 systems.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# 1. Static library: .ssf decryptor, unpacker, skin.ini parser & WIC image loader
add_library(wetype_ssf STATIC
    src/ssf/zlib_tiny.cpp
    src/ssf/ssf_parser.cpp
)
target_include_directories(wetype_ssf PUBLIC src)
target_link_libraries(wetype_ssf PUBLIC
    bcrypt
    windowscodecs
    ole32
    shlwapi
)

# 2. Core Render Hook DLL (loaded into wetype_renderer.exe UI thread via WH_CALLWNDPROC)
add_library(WeTypeSkinHook SHARED
    src/hook/d2d_skin_renderer.cpp
    src/hook/skin_background.cpp
    src/hook/dllmain.cpp
)
target_include_directories(WeTypeSkinHook PRIVATE src)
target_link_libraries(WeTypeSkinHook PRIVATE
    wetype_ssf
    d2d1
    dwrite
    gdi32
    user32
    ole32
    shlwapi
)
set_target_properties(WeTypeSkinHook PROPERTIES PREFIX "" OUTPUT_NAME "WeTypeSkinHook")

option(WETYPE_X64_HOST_ONLY "Build the x64 renderer components for the ARM64 package" OFF)
if(WETYPE_X64_HOST_ONLY)
    add_executable(WeTypeSkinHost WIN32 src/manager/x64_host.cpp)
    target_include_directories(WeTypeSkinHost PRIVATE src)
    target_link_libraries(WeTypeSkinHost PRIVATE user32)
    return()
endif()

# ImGUI: Fetch from GitHub if not already available
include(FetchContent)
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.89.8.zip
    URL_HASH SHA256=16b9d46385fb38340691c4dce7cf4547b161866f9c85fa588293df27e1667bfd
    SOURCE_DIR ${CMAKE_BINARY_DIR}/imgui
)
FetchContent_MakeAvailable(imgui)

# ImGUI sources and headers
set(IMGUI_DIR ${CMAKE_BINARY_DIR}/imgui)
set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

# 3. Skin Manager GUI & CLI Controller (WeTypeSkinMgr.exe) - Modern ImGUI + Tray version
add_executable(WeTypeSkinMgr WIN32
    src/manager/main_new.cpp
    src/manager/app_controller.cpp
    src/manager/app_controller.h
    src/manager/renderer_arch.h
    src/manager/renderer_hook.h
    src/manager/tray_manager.cpp
    src/manager/tray_manager.h
    src/manager/imgui_renderer.cpp
    src/manager/imgui_renderer.h
    src/manager/config_manager.cpp
    src/manager/config_manager.h
    ${IMGUI_SOURCES}
)
target_include_directories(WeTypeSkinMgr PRIVATE
    src
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)
target_link_libraries(WeTypeSkinMgr PRIVATE
    wetype_ssf
    d3d11
    dxgi
    d2d1
    dwrite
    gdi32
    user32
    comdlg32
    shell32
    ole32
    shlwapi
)

# 4. Automated verification & offline 9-slice render test CLI
add_executable(test_ssf_and_9slice
    src/tests/test_ssf_and_9slice.cpp
)
target_include_directories(test_ssf_and_9slice PRIVATE src)
target_link_libraries(test_ssf_and_9slice PRIVATE
    wetype_ssf
    d2d1
    dwrite
    gdi32
    user32
    ole32
    windowscodecs
)

add_executable(test_startup_options
    src/tests/test_startup_options.cpp
)
target_include_directories(test_startup_options PRIVATE src)
add_test(NAME startup_options COMMAND test_startup_options)

add_executable(test_skin_ui_helpers
    src/tests/test_skin_ui_helpers.cpp
)
target_include_directories(test_skin_ui_helpers PRIVATE src)
target_link_libraries(test_skin_ui_helpers PRIVATE wetype_ssf)
add_test(NAME skin_ui_helpers COMMAND test_skin_ui_helpers)

add_executable(test_renderer_arch src/tests/test_renderer_arch.cpp)
target_include_directories(test_renderer_arch PRIVATE src)
add_dependencies(test_renderer_arch WeTypeSkinHook)
add_test(NAME renderer_arch COMMAND test_renderer_arch "$<TARGET_FILE:WeTypeSkinHook>")

add_executable(test_skin_background src/tests/test_skin_background.cpp src/hook/skin_background.cpp)
target_include_directories(test_skin_background PRIVATE src)
target_link_libraries(test_skin_background PRIVATE wetype_ssf d2d1 gdi32)
add_test(NAME skin_background COMMAND test_skin_background)

# The DLL only activates in a renderer process. Keep the isolated test host
# outside bin and give it a tiny directory skin made from existing artwork.
set(FIXTURE_DIR "${CMAKE_BINARY_DIR}/tests")
configure_file(installer/assets/wetypeskin-installer-panel.bmp "${FIXTURE_DIR}/skin/panel.bmp" COPYONLY)
file(WRITE "${FIXTURE_DIR}/skin/skin.ini" "[Scheme_H1]\npic=panel.bmp\n")
add_executable(test_renderer_lifecycle src/tests/test_renderer_lifecycle.cpp)
target_include_directories(test_renderer_lifecycle PRIVATE src)
target_link_libraries(test_renderer_lifecycle PRIVATE user32)
add_dependencies(test_renderer_lifecycle WeTypeSkinHook)
set_target_properties(test_renderer_lifecycle PROPERTIES OUTPUT_NAME wetype_renderer
    RUNTIME_OUTPUT_DIRECTORY "${FIXTURE_DIR}")
foreach(CONFIG DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(test_renderer_lifecycle PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${CONFIG} "${FIXTURE_DIR}")
endforeach()
add_test(NAME renderer_lifecycle COMMAND test_renderer_lifecycle "$<TARGET_FILE:WeTypeSkinHook>" "${FIXTURE_DIR}/skin")
set_tests_properties(renderer_lifecycle PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)

# Make the built application self-contained for the QUICK_START.md launch command.
# The manager searches beside the executable for skins/ and the hook DLL.
add_custom_command(TARGET WeTypeSkinMgr POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/skins"
            "$<TARGET_FILE_DIR:WeTypeSkinMgr>/skins"
    VERBATIM
)
