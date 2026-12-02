set(bearssl "${CMAKE_CURRENT_LIST_DIR}/../../ext/bearssl")
if(NOT EXISTS "${bearssl}/src/ec/ecdsa_i31_vrfy_raw.c")
    message(FATAL_ERROR "Initialize the pinned ext/bearssl submodule")
endif()

# P-256 verification and SHA-256, including the i31 verifier's curve tables.
# The firmware target contains neither a signing key path nor TLS.
add_library(uff_image_crypto OBJECT
    ${bearssl}/src/codec/ccopy.c
    ${bearssl}/src/codec/dec32be.c
    ${bearssl}/src/codec/enc32be.c
    ${bearssl}/src/ec/ec_p256_m31.c
    ${bearssl}/src/ec/ec_secp256r1.c
    ${bearssl}/src/ec/ec_secp384r1.c
    ${bearssl}/src/ec/ec_secp521r1.c
    ${bearssl}/src/ec/ecdsa_i31_bits.c
    ${bearssl}/src/ec/ecdsa_i31_vrfy_raw.c
    ${bearssl}/src/hash/sha2small.c
    ${bearssl}/src/int/i31_add.c
    ${bearssl}/src/int/i31_bitlen.c
    ${bearssl}/src/int/i31_decmod.c
    ${bearssl}/src/int/i31_decode.c
    ${bearssl}/src/int/i31_encode.c
    ${bearssl}/src/int/i31_fmont.c
    ${bearssl}/src/int/i31_iszero.c
    ${bearssl}/src/int/i31_modpow.c
    ${bearssl}/src/int/i31_montmul.c
    ${bearssl}/src/int/i31_muladd.c
    ${bearssl}/src/int/i31_ninv31.c
    ${bearssl}/src/int/i31_rshift.c
    ${bearssl}/src/int/i31_sub.c
    ${bearssl}/src/int/i31_tmont.c
    ${bearssl}/src/int/i32_div32.c
)
target_compile_features(uff_image_crypto PRIVATE c_std_11)
target_include_directories(uff_image_crypto PRIVATE ${bearssl}/inc ${bearssl}/src)
target_include_directories(uff_core PRIVATE ${bearssl}/inc)
target_sources(uff_core PRIVATE image.c semver.c $<TARGET_OBJECTS:uff_image_crypto>)
