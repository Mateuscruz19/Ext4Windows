# Test suite using Catch2 (amalgamated, no install needed)

# Catch2 amalgamated source
add_library(catch2_main STATIC
    ${CMAKE_SOURCE_DIR}/external/catch2/catch_amalgamated.cpp
)
target_include_directories(catch2_main PUBLIC
    ${CMAKE_SOURCE_DIR}/external/catch2
)

# Common include dirs for test files
set(TEST_INCLUDES
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/external/lwext4/include
    ${CMAKE_BINARY_DIR}/external/lwext4/include
)

# --- Unit tests (no ext4/WinFsp dependencies) ---

add_executable(test_validation test_validation.cpp)
target_include_directories(test_validation PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_validation PRIVATE catch2_main)
target_compile_definitions(test_validation PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_string_utils test_string_utils.cpp)
target_include_directories(test_string_utils PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_string_utils PRIVATE catch2_main)
target_compile_definitions(test_string_utils PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_timestamps test_timestamps.cpp)
target_include_directories(test_timestamps PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_timestamps PRIVATE catch2_main)
target_compile_definitions(test_timestamps PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_permissions test_permissions.cpp)
target_include_directories(test_permissions PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_permissions PRIVATE catch2_main)
target_compile_definitions(test_permissions PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_format_size test_format_size.cpp)
target_include_directories(test_format_size PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_format_size PRIVATE catch2_main)
target_compile_definitions(test_format_size PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_cli_args test_cli_args.cpp)
target_include_directories(test_cli_args PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_cli_args PRIVATE catch2_main)
target_compile_definitions(test_cli_args PRIVATE UNICODE _UNICODE NOMINMAX)

# --- Integration tests (need lwext4 + block device code) ---

add_executable(test_blockdev
    test_blockdev.cpp
    ${CMAKE_SOURCE_DIR}/src/blockdev_file.cpp
    ${CMAKE_SOURCE_DIR}/src/blockdev_partition.cpp
    ${CMAKE_SOURCE_DIR}/src/partition_scanner.cpp
)
target_include_directories(test_blockdev PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_blockdev PRIVATE catch2_main lwext4)
target_compile_definitions(test_blockdev PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(test_modern_ext4 test_modern_ext4.cpp)
target_include_directories(test_modern_ext4 PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_modern_ext4 PRIVATE catch2_main lwext4)
target_compile_definitions(test_modern_ext4 PRIVATE UNICODE _UNICODE NOMINMAX)

# --- Real mounts (need WinFsp installed) ---

# Copy the WinFsp DLL next to the test programs
add_custom_target(winfsp_dll_for_tests
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_winfsp_dll}" "${CMAKE_CURRENT_BINARY_DIR}"
)

# Mounts an image as a drive and uses it through normal Windows calls
add_executable(test_filesystem
    test_filesystem.cpp
    ${CMAKE_SOURCE_DIR}/src/ext4_filesystem.cpp
    ${CMAKE_SOURCE_DIR}/src/blockdev_file.cpp
)
target_include_directories(test_filesystem PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_filesystem PRIVATE catch2_main lwext4 WinFsp::WinFsp)
target_compile_definitions(test_filesystem PRIVATE UNICODE _UNICODE NOMINMAX)
add_dependencies(test_filesystem winfsp_dll_for_tests)

# Same program as ext4w, but with its own server, so running the tests never
# touches the drives of an installed copy
get_target_property(_ext4w_sources ext4w SOURCES)
list(TRANSFORM _ext4w_sources PREPEND "${CMAKE_SOURCE_DIR}/")
add_executable(ext4w_test ${_ext4w_sources})
target_include_directories(ext4w_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ext4w_test PRIVATE lwext4 WinFsp::WinFsp)
target_compile_definitions(ext4w_test PRIVATE
    UNICODE _UNICODE NOMINMAX EXT4W_CLI_ONLY EXT4W_TEST_INSTANCE)
add_dependencies(ext4w_test winfsp_dll_for_tests)

# Runs ext4w_test.exe the way a user would and checks output and exit codes
add_executable(test_cli_run test_cli_run.cpp ${CMAKE_SOURCE_DIR}/src/blockdev_file.cpp)
target_include_directories(test_cli_run PRIVATE ${TEST_INCLUDES})
target_link_libraries(test_cli_run PRIVATE catch2_main lwext4)
target_compile_definitions(test_cli_run PRIVATE UNICODE _UNICODE NOMINMAX EXT4W_TEST_INSTANCE)
add_dependencies(test_cli_run ext4w_test ext4windows)

# Register all tests with CTest
enable_testing()
add_test(NAME validation    COMMAND test_validation)
add_test(NAME string_utils  COMMAND test_string_utils)
add_test(NAME timestamps    COMMAND test_timestamps)
add_test(NAME permissions   COMMAND test_permissions)
add_test(NAME format_size   COMMAND test_format_size)
add_test(NAME cli_args      COMMAND test_cli_args)
add_test(NAME blockdev      COMMAND test_blockdev)
add_test(NAME modern_ext4   COMMAND test_modern_ext4)
add_test(NAME filesystem    COMMAND test_filesystem)
add_test(NAME cli_run       COMMAND test_cli_run)

# Both pick a free drive letter, so they must not run at the same time
set_tests_properties(filesystem cli_run PROPERTIES RESOURCE_LOCK drive_letters TIMEOUT 120)
