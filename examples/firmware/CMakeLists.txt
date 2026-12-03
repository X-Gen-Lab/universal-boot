cmake_minimum_required(VERSION 3.22)
get_filename_component(uff_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT UFF_BOARD OR NOT UFF_PUBLIC_KEY OR NOT UFF_KEY_ID)
    message(FATAL_ERROR "Set UFF_BOARD, UFF_PUBLIC_KEY (SEC1) and UFF_KEY_ID")
endif()
get_filename_component(UFF_BOARD "${UFF_BOARD}" ABSOLUTE)
get_filename_component(UFF_PUBLIC_KEY "${UFF_PUBLIC_KEY}" ABSOLUTE)
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
find_program(python NAMES python3 REQUIRED)
set(root_key_options)
if(UFF_ROOT_PUBLIC_KEY OR UFF_ROOT_KEY_ID)
    get_filename_component(UFF_ROOT_PUBLIC_KEY "${UFF_ROOT_PUBLIC_KEY}" ABSOLUTE)
    set(root_key_options --root-public-key "${UFF_ROOT_PUBLIC_KEY}" --root-key-id "${UFF_ROOT_KEY_ID}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${UFF_ROOT_PUBLIC_KEY}")
endif()
execute_process(COMMAND "${python}" "${uff_repo}/tools/config/board_config.py"
    --board "${UFF_BOARD}" --public-key "${UFF_PUBLIC_KEY}"
    --key-id "${UFF_KEY_ID}" ${root_key_options} --out "${generated}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${generated}/host.json" profile)
string(JSON UFF_CPU GET "${profile}" cpu)
string(JSON device GET "${profile}" device)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${UFF_BOARD}" "${UFF_PUBLIC_KEY}" "${uff_repo}/VERSION"
    "${uff_repo}/tools/config/board_config.py"
    "${uff_repo}/ports/vendor/stm32/devices/${device}.toml")
set(CMAKE_TOOLCHAIN_FILE "${uff_repo}/cmake/toolchains/arm-none-eabi.cmake")
project(UffReference LANGUAGES C ASM)
add_subdirectory("${uff_repo}" platform EXCLUDE_FROM_ALL)
find_program(objcopy arm-none-eabi-objcopy REQUIRED)
if(UFF_CPU STREQUAL "cortex-m3")
    set(external_irqs 43)
else()
    set(external_irqs 82)
endif()

function(uff_firmware name main script)
    add_executable(${name} "${main}" startup.S
        "${uff_repo}/ports/vendor/stm32/stm32_flash.c"
        "${uff_repo}/ports/vendor/stm32/write_policy.c"
        "${uff_repo}/ports/vendor/stm32/stm32_system.c"
        "${uff_repo}/ports/vendor/stm32/stm32_image.c"
        "${uff_repo}/ports/arch/cortex_m/cortex_m.c"
        "${uff_repo}/ports/arch/cortex_m/transfer.S"
        "${generated}/board_config.c")
    target_link_libraries(${name} PRIVATE UniversalBoot::core)
    target_compile_definitions(${name} PRIVATE UFF_EXTERNAL_IRQS=${external_irqs})
    target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    target_include_directories(${name} PRIVATE "${generated}" "${CMAKE_CURRENT_SOURCE_DIR}"
        "${uff_repo}/ports/arch/cortex_m" "${uff_repo}/ports/vendor/stm32")
    set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS "${generated}/${script}")
    target_link_options(${name} PRIVATE "-T${generated}/${script}"
        "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${name}.map" -Wl,--print-memory-usage)
    set_target_properties(${name} PROPERTIES SUFFIX ".elf" C_STANDARD 11 C_EXTENSIONS NO)
    add_custom_command(TARGET ${name} POST_BUILD COMMAND "${objcopy}"
        -O binary "$<TARGET_FILE:${name}>" "${CMAKE_CURRENT_BINARY_DIR}/${name}.bin")
endfunction()

set(UFF_APP_SELF_TEST_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/reference_self_test.c"
    CACHE FILEPATH "C source implementing the APP's bool uff_product_self_test(void)")

if(EXISTS "${generated}/stage1a.ld")
    uff_firmware(boot stage0_main.c boot.ld)
    target_compile_definitions(boot PRIVATE UFF_STAGE0_BUILD=1)
    uff_firmware(stage1a boot_main.c stage1a.ld)
    uff_firmware(stage1b boot_main.c stage1b.ld)
    target_sources(stage1a PRIVATE maintenance.c)
    target_sources(stage1b PRIVATE maintenance.c)
else()
    uff_firmware(boot boot_main.c boot.ld)
    target_sources(boot PRIVATE maintenance.c)
endif()
uff_firmware(app app_main.c app.ld)
target_sources(app PRIVATE app_start.c "${UFF_APP_SELF_TEST_SOURCE}")
string(JSON strategy GET "${profile}" strategy)
if(strategy STREQUAL "xip")
    uff_firmware(app_b app_main.c app_b.ld)
    target_sources(app_b PRIVATE app_start.c "${UFF_APP_SELF_TEST_SOURCE}")
endif()
