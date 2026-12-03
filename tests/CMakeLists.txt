if(NOT EXISTS "${PROJECT_SOURCE_DIR}/ext/googletest/CMakeLists.txt")
    message(FATAL_ERROR "Initialize ext/googletest before building tests")
endif()
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory("${PROJECT_SOURCE_DIR}/ext/googletest" googletest EXCLUDE_FROM_ALL)

add_executable(uff_behavior
    behavior/storage_test.cpp
    behavior/spi_nor_test.cpp
    behavior/state_test.cpp
    behavior/image_test.cpp
    behavior/update_test.cpp
    "${PROJECT_SOURCE_DIR}/examples/firmware/maintenance.c"
    "${PROJECT_SOURCE_DIR}/examples/firmware/app_start.c"
    "${PROJECT_SOURCE_DIR}/examples/firmware/reference_self_test.c"
    behavior/stage0_test.cpp
    behavior/protocol_test.cpp
    support/native/flash_model.c
)
set_target_properties(uff_behavior PROPERTIES
    C_STANDARD 11 C_EXTENSIONS NO
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_compile_features(uff_behavior PRIVATE cxx_std_17)
target_include_directories(uff_behavior PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support"
    "${PROJECT_SOURCE_DIR}/examples/firmware" "${PROJECT_SOURCE_DIR}/ports/vendor/stm32")
target_link_libraries(uff_behavior PRIVATE UniversalBoot::core GTest::gmock_main)
include(GoogleTest)
gtest_discover_tests(uff_behavior DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS behavior TIMEOUT 300)

find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
function(uff_python_test name)
    add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}" ${ARGN})
    set_tests_properties(${name} PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/tools/image:${PROJECT_SOURCE_DIR}/tools/update"
        LABELS integration
        TIMEOUT 300
    )
endfunction()
uff_python_test(hil.contract tests/integration/hil_test.py)
uff_python_test(config.profiles tests/integration/config_test.py)
uff_python_test(release.attachments tests/integration/release_attachment_test.py)
uff_python_test(compatibility.receipt tests/integration/compatibility_receipt_test.py)
uff_python_test(image.tools -m unittest discover -s tools/image/tests -v)
uff_python_test(host.tools -m unittest discover -s tools/update/tests -v)
uff_python_test(sdk.relocated tests/integration/sdk_test.py
    "${CMAKE_COMMAND}" "${PROJECT_BINARY_DIR}")
if(TARGET uff_native)
    set_property(TEST host.tools APPEND PROPERTY ENVIRONMENT
        "UFF_NATIVE_TEST_BINARY=$<TARGET_FILE:uff_native>")
    uff_python_test(release.integration tests/integration/release_test.py
        --native $<TARGET_FILE:uff_native>)
    uff_python_test(recovery.history tests/integration/recovery_history.py
        replay $<TARGET_FILE:uff_native>)
    uff_python_test(protocol.native tests/integration/protocol_native.py
        --native $<TARGET_FILE:uff_native>)
endif()
