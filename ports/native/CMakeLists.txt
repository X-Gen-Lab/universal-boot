if(NOT UNIX)
    message(FATAL_ERROR "The Native file-flash reference port requires POSIX")
endif()
add_executable(uff_native main.c file_flash.c can_link.c ota.c)
target_compile_features(uff_native PRIVATE c_std_11)
target_compile_definitions(uff_native PRIVATE _POSIX_C_SOURCE=200809L
    $<$<PLATFORM_ID:Darwin>:_DARWIN_C_SOURCE>
    UFF_BOOT_VERSION="${UFF_SEMVER}")
target_link_libraries(uff_native PRIVATE uff_core)
