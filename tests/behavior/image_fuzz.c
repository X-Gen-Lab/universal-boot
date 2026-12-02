/**
 * \file            image_fuzz.c
 * \brief           Exercise UFI1 framing, metadata and SemVer under libFuzzer.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/image.h"

#include "image_vector.h"

#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    uff_image_key_t key = {.key_id = 19};
    memcpy(key.public_key, kPublicPoint, sizeof(key.public_key));
    const uff_image_policy_t policy = {.vendor_id = 7,
                                       .product_id = 9,
                                       .component_id = 2,
                                       .hardware_revision = 4,
                                       .security_floor = 42,
                                       .boot_version = "1.0.0",
                                       .kind = UFF_IMAGE_APP,
                                       .execution_address = 0x080200e0,
                                       .keys = &key,
                                       .key_count = 1};
    uff_image_t info;
    uint32_t extent;
    if (uff_image_envelope_size(data, size, &extent) == UFF_OK &&
        extent <= size) {
        (void)uff_image_preflight(&policy, data, extent, &info);
    } else {
        (void)uff_image_preflight(&policy, data, size, &info);
    }
    /* Retain a valid outer framing to exercise arbitrary TLV contents. */
    uint8_t envelope[sizeof(kSignedEnvelope)];
    memcpy(envelope, kSignedEnvelope, sizeof(envelope));
    size_t budget = sizeof(envelope) - 64u - UFF_IMAGE_FIXED_HEADER;
    size_t count = size < budget ? size : budget;
    envelope[44] = (uint8_t)count;
    memset(envelope + UFF_IMAGE_FIXED_HEADER, 0, budget);
    if (count) {
        memcpy(envelope + UFF_IMAGE_FIXED_HEADER, data, count);
    }
    (void)uff_image_preflight(&policy, envelope, sizeof(envelope), &info);
    char version[UFF_IMAGE_VERSION_MAX + 1u];
    count = size < UFF_IMAGE_VERSION_MAX ? size : UFF_IMAGE_VERSION_MAX;
    if (count) {
        memcpy(version, data, count);
    }
    version[count] = '\0';
    int order;
    (void)uff_semver_compare(version, "1.0.0", &order);
    return 0;
}
