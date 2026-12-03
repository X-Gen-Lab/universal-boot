cmake_minimum_required(VERSION 3.22)

include(cmake/ProjectVersion.cmake)
project(UniversalBoot VERSION ${UFF_NUMERIC_VERSION} LANGUAGES C)

option(UFF_BUILD_TESTS "Build the Native behavior and integration tests" OFF)
option(UFF_BUILD_NATIVE "Build the file-backed reference device" OFF)
option(UFF_BUILD_FUZZ "Build native Clang/libFuzzer entry points" OFF)
if(CMAKE_CROSSCOMPILING AND (UFF_BUILD_TESTS OR UFF_BUILD_NATIVE))
    message(FATAL_ERROR "Select a native toolchain for the host targets")
endif()
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(uff_core STATIC
    src/storage/storage.c
    src/storage/state.c
    src/update/update.c
    src/update/invariant.c
    src/install/install.c
    src/boot/boot.c
    src/stage0/stage0.c
    src/protocol/frame.c
    src/protocol/gatt.c
    src/protocol/service.c
    sdk/app/app.c
    ports/storage/spi_nor.c
)
add_library(UniversalBoot::core ALIAS uff_core)
set_target_properties(uff_core PROPERTIES
    EXPORT_NAME core
    OUTPUT_NAME uff
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
)
target_compile_features(uff_core PUBLIC c_std_11)
target_include_directories(uff_core PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(uff_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_subdirectory(src/image)
set_target_properties(uff_image_crypto PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
if(UFF_BUILD_FUZZ)
    foreach(target IN ITEMS uff_core uff_image_crypto)
        target_compile_options(${target} PRIVATE
            -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
    endforeach()
    add_subdirectory(tests/fuzz)
endif()

if(UFF_BUILD_NATIVE)
    add_subdirectory(ports/native)
endif()
if(UFF_BUILD_TESTS)
    enable_language(CXX)
    enable_testing()
    add_subdirectory(tests)
endif()

set(uff_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/UniversalBoot")
configure_package_config_file(cmake/UniversalBootConfig.cmake.in
    "${PROJECT_BINARY_DIR}/UniversalBootConfig.cmake"
    INSTALL_DESTINATION "${uff_cmake_dir}"
)
configure_file(cmake/UniversalBootConfigVersion.cmake.in
    "${PROJECT_BINARY_DIR}/UniversalBootConfigVersion.cmake" @ONLY)
install(TARGETS uff_core EXPORT UniversalBootTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/uff DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT UniversalBootTargets NAMESPACE UniversalBoot::
    DESTINATION "${uff_cmake_dir}")
install(FILES "${PROJECT_BINARY_DIR}/UniversalBootConfig.cmake"
    "${PROJECT_BINARY_DIR}/UniversalBootConfigVersion.cmake"
    DESTINATION "${uff_cmake_dir}")
install(FILES LICENSE VERSION DESTINATION "${CMAKE_INSTALL_DATADIR}/UniversalBoot")
install(FILES ext/bearssl/LICENSE.txt
    DESTINATION "${CMAKE_INSTALL_DATADIR}/UniversalBoot/licenses"
    RENAME BearSSL-LICENSE.txt)
