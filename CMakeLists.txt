cmake_minimum_required(VERSION 3.16)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
project(Ext4Windows VERSION 2.0.0 LANGUAGES C CXX)

# The version above is the only one to change. The code gets it here, the
# resource file writes it in the .exe, and the installer reads it from there.
add_compile_definitions(EXT4W_VERSION="${PROJECT_VERSION}"
    EXT4W_VERSION_NUMBERS=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Put the Visual C++ library inside the .exe. An older copy of it on the
# computer crashes programs made with a newer compiler.
#
# Docs: https://cmake.org/cmake/help/latest/variable/CMAKE_MSVC_RUNTIME_LIBRARY.html
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# WinFsp
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
find_package(WinFsp REQUIRED)

# The official WinFsp installer goes inside the .exe (see src/winfsp_setup.hpp).
# The script says which one, and a file with another SHA-256 stops the build.
# Docs: https://cmake.org/cmake/help/latest/command/file.html#download
file(READ scripts/install-winfsp.ps1 _script)
string(REGEX MATCH "winFspVersion = '([^']+)'" _ "${_script}")
set(WINFSP_VERSION "${CMAKE_MATCH_1}")
string(REGEX MATCH "winFspUrl = '([^']+)'" _ "${_script}")
set(_winfsp_url "${CMAKE_MATCH_1}")
string(REGEX MATCH "winFspSha256 = '([^']+)'" _ "${_script}")
file(DOWNLOAD "${_winfsp_url}" "${CMAKE_BINARY_DIR}/winfsp.msi"
    EXPECTED_HASH "SHA256=${CMAKE_MATCH_1}" TLS_VERIFY ON)
include_directories("${CMAKE_BINARY_DIR}")   # where the resource file finds it
add_compile_definitions(EXT4W_WINFSP_VERSION="${WINFSP_VERSION}")

# WebView2 — embedded Chromium browser for the GUI
# The SDK lives in external/webview2/ (downloaded from NuGet).
# Uses WebView2LoaderStatic.lib so no extra DLL is needed at runtime.
# The WebView2 Runtime itself is built into Windows 10/11 (via Edge).
find_package(WebView2 REQUIRED)

# lwext4
set(LIB_ONLY ON CACHE BOOL "" FORCE)
add_subdirectory(external/lwext4)
target_include_directories(lwext4 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/external/lwext4/include"
    "${CMAKE_CURRENT_BINARY_DIR}/external/lwext4/include"
)

# lwext4 has room for 2 file systems by default. Windows has 26 drive letters.
target_compile_definitions(lwext4 PUBLIC
    CONFIG_EXT4_BLOCKDEVS_COUNT=26 CONFIG_EXT4_MOUNTPOINTS_COUNT=26)

add_executable(ext4windows
    src/main.cpp
    src/ext4_filesystem.cpp
    src/blockdev_file.cpp
    src/blockdev_partition.cpp
    src/partition_scanner.cpp
    src/server.cpp
    src/client.cpp
    src/tray_icon.cpp
    src/interactive.cpp
    src/gui/gui_main.cpp
    src/ext4windows.rc
)

# The GUI page, icon and WinFsp installer are packed into the .exe by the resource file. CMake
# does not see that by itself, so list them here to rebuild when they change.
set_source_files_properties(src/ext4windows.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/gui.html;${CMAKE_CURRENT_SOURCE_DIR}/assets/ext4windows.ico;${CMAKE_BINARY_DIR}/winfsp.msi"
)

target_include_directories(ext4windows PRIVATE src)

target_link_libraries(ext4windows PRIVATE
    lwext4
    WinFsp::WinFsp
    WebView2::WebView2
)

target_compile_definitions(ext4windows PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
)

# ext4w: the same commands and server without the window. No WebView2 needed,
# so it can be downloaded on its own.
add_executable(ext4w
    src/main.cpp
    src/ext4_filesystem.cpp
    src/blockdev_file.cpp
    src/blockdev_partition.cpp
    src/partition_scanner.cpp
    src/server.cpp
    src/client.cpp
    src/tray_icon.cpp
    src/ext4windows.rc
)
target_include_directories(ext4w PRIVATE src)
target_link_libraries(ext4w PRIVATE lwext4 WinFsp::WinFsp)
target_compile_definitions(ext4w PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    EXT4W_CLI_ONLY
)

# For testing only: use a separate server, apart from an installed copy
option(EXT4W_TEST_INSTANCE "Use a separate background server" OFF)
if(EXT4W_TEST_INSTANCE)
    target_compile_definitions(ext4windows PRIVATE EXT4W_TEST_INSTANCE)
    target_compile_definitions(ext4w PRIVATE EXT4W_TEST_INSTANCE)
endif()

# Tests (Catch2)
add_subdirectory(tests)
