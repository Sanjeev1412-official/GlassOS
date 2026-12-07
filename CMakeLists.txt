cmake_minimum_required(VERSION 3.20)
project(SHELLIX LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Enforce x64 only
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SHELLIX supports x64 builds only.")
endif()

# Output both targets into the same bin/ directory
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

foreach(OUTPUTCONFIG IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    string(TOUPPER "${OUTPUTCONFIG}" OUTPUTCONFIG_UPPER)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${OUTPUTCONFIG_UPPER} "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${OUTPUTCONFIG_UPPER} "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY_${OUTPUTCONFIG_UPPER} "${CMAKE_BINARY_DIR}/lib")
endforeach()

add_compile_definitions(
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# ------------------------------------------------------------------------------
# Target 1: LiquidBarTAP.dll (XAML Diagnostics TAP Engine)
# ------------------------------------------------------------------------------
add_library(LiquidBarTAP SHARED
    src/tap/DllMain.cpp
    src/tap/LiquidBarTAP.cpp
    src/tap/LiquidBarTAP.h
    src/tap/VisualTreeStyler.cpp
    src/tap/VisualTreeStyler.h
    src/tap/RefractionEngine.cpp
    src/tap/RefractionEngine.h
    src/tap/LiquidBarTAP.def
)

target_include_directories(LiquidBarTAP PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tap
)

target_compile_options(LiquidBarTAP PRIVATE
    /W4
    /EHsc
    /permissive-
)

target_link_libraries(LiquidBarTAP PRIVATE
    windowsapp
    d3d11
    dxgi
    d3dcompiler
    dxguid
    ole32
    oleaut32
    user32
)

# ------------------------------------------------------------------------------
# Target 2: LiquidBar.exe (Controller & System Tray App)
# ------------------------------------------------------------------------------
add_executable(LiquidBar WIN32
    src/controller/main.cpp
    src/controller/SettingsLoader.cpp
    src/controller/SettingsLoader.h
    src/controller/PipeClient.cpp
    src/controller/PipeClient.h
    src/controller/XamlInjector.cpp
    src/controller/XamlInjector.h
)

target_include_directories(LiquidBar PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller
)

target_compile_options(LiquidBar PRIVATE
    /W4
    /EHsc
    /permissive-
)

target_link_libraries(LiquidBar PRIVATE
    windowsapp
    shell32
    user32
    ole32
    advapi32
)

# Copy default settings.json next to LiquidBar.exe in bin/
add_custom_command(TARGET LiquidBar POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/settings.json"
        "$<TARGET_FILE_DIR:LiquidBar>/settings.json"
    COMMENT "Copying settings.json to output bin directory"
)

# ------------------------------------------------------------------------------
# Target 3: LiquidStart.exe (custom liquid-glass Start menu)
# ------------------------------------------------------------------------------
add_executable(LiquidStart WIN32
    src/start/LiquidStart.cpp
    src/start/StartRenderer.cpp
    src/start/StartRenderer.h
    src/start/StartModel.h
    src/start/glassos.rc
    src/controller/SettingsLoader.cpp
    src/controller/SettingsLoader.h
)

target_include_directories(LiquidStart PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller
    ${CMAKE_CURRENT_SOURCE_DIR}/src/start
)

target_compile_options(LiquidStart PRIVATE
    /W4
    /EHsc
    /permissive-
)

target_link_libraries(LiquidStart PRIVATE
    windowsapp
    d3d11
    dxgi
    d3dcompiler
    dcomp
    d2d1
    dwrite
    windowscodecs
    shell32
    shlwapi
    user32
    gdi32
    ole32
    oleaut32
    uuid
    advapi32
)

# start.json (pinned tiles, frost, theme) next to LiquidStart.exe
add_custom_command(TARGET LiquidStart POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/start.json"
        "$<TARGET_FILE_DIR:LiquidStart>/start.json"
    COMMENT "Copying start.json to output bin directory"
)

# ------------------------------------------------------------------------------
# Target 4: GlassOS.exe (Unified single executable: Taskbar + Start menu)
# ------------------------------------------------------------------------------
add_executable(GlassOS WIN32
    src/start/LiquidStart.cpp
    src/start/StartRenderer.cpp
    src/start/StartRenderer.h
    src/start/GlassPanel.cpp
    src/start/GlassPanel.h
    src/start/StartModel.h
    src/start/glassos.rc
    src/controller/BarController.cpp
    src/controller/BarController.h
    src/controller/SettingsLoader.cpp
    src/controller/SettingsLoader.h
    src/controller/PipeClient.cpp
    src/controller/PipeClient.h
    src/controller/XamlInjector.cpp
    src/controller/XamlInjector.h
)

target_compile_definitions(GlassOS PRIVATE
    GLASSOS_UNIFIED
)

target_include_directories(GlassOS PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller
    ${CMAKE_CURRENT_SOURCE_DIR}/src/start
)

target_compile_options(GlassOS PRIVATE
    /W4
    /EHsc
    /permissive-
)

target_link_libraries(GlassOS PRIVATE
    windowsapp
    d3d11
    dxgi
    d3dcompiler
    dcomp
    d2d1
    dwrite
    windowscodecs
    shell32
    shlwapi
    user32
    gdi32
    ole32
    oleaut32
    uuid
    advapi32
)

add_dependencies(GlassOS LiquidBarTAP)

add_custom_command(TARGET GlassOS POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/settings.json"
        "$<TARGET_FILE_DIR:GlassOS>/settings.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/start.json"
        "$<TARGET_FILE_DIR:GlassOS>/start.json"
    COMMENT "Copying settings.json and start.json next to GlassOS.exe"
)

# ------------------------------------------------------------------------------
# Target 5: GlassOS_Setup.exe (Self-extracting GUI installer & uninstaller)
# ------------------------------------------------------------------------------
add_executable(GlassOS_Setup WIN32
    src/installer/installer.cpp
    src/installer/installer.rc
)

target_include_directories(GlassOS_Setup PRIVATE
    ${CMAKE_BINARY_DIR}/bin
)

target_compile_options(GlassOS_Setup PRIVATE
    /W4
    /EHsc
    /permissive-
)

target_link_libraries(GlassOS_Setup PRIVATE
    d3d11
    dxgi
    d3dcompiler
    dcomp
    d2d1
    dwrite
    windowscodecs
    shell32
    shlwapi
    ole32
    comctl32
    advapi32
    user32
    gdi32
)

add_dependencies(GlassOS_Setup GlassOS LiquidBarTAP)
set_source_files_properties(src/installer/installer.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/bin/GlassOS.exe;${CMAKE_BINARY_DIR}/bin/LiquidBarTAP.dll"
)
