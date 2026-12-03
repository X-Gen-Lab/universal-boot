cmake_minimum_required(VERSION 3.22)
project(UffStateCost LANGUAGES C)
add_subdirectory("${UFF_SOURCE}" core)
foreach(board IN ITEMS nucleo-f103rb stm32f407g-disc1)
    add_executable(${board}
        state_cost.c
        "${UFF_PROFILES}/${board}/board_config.c"
        "${UFF_SOURCE}/tests/support/native/flash_model.c")
    target_compile_features(${board} PRIVATE c_std_11)
    target_include_directories(${board} PRIVATE
        "${UFF_PROFILES}/${board}"
        "${UFF_SOURCE}/tests/support/native"
        "${UFF_SOURCE}/ports/vendor/stm32")
    target_link_libraries(${board} PRIVATE UniversalBoot::core)
endforeach()
