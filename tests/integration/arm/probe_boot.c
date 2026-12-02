/**
 * \file            probe_boot.c
 * \brief           Verify and boot a signed payload on MPS2.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "cortex_m.h"
#include "probe_config.h"
#include "semihost.h"
#include "stm32_port.h"
#include "uff/image.h"
#include <string.h>

static bool s_corrupt;
static bool s_bad_vector;

static uff_status_t read_slot(void* context, uint64_t offset, void* out,
                              size_t length) {
    (void)context;
    memcpy(out, (const void*)(uintptr_t)(0x10000u + offset), length);
    if (s_bad_vector && offset == 512u && length >= 8u) {
        ((uint8_t*)out)[0] |= 1u; /* unaligned MSP in a signed candidate */
    }
    if (s_corrupt && length && offset + length == UFF_TEST_IMAGE_SIZE) {
        ((uint8_t*)out)[length - 1u] ^= 1u;
    }
    return UFF_OK;
}

static uff_status_t sector_at(void* context, uint64_t offset,
                              uff_sector_t* sector) {
    (void)context;
    if (offset >= UFF_TEST_IMAGE_SIZE) {
        return UFF_ERR_RANGE;
    }
    *sector = (uff_sector_t){0, UFF_TEST_IMAGE_SIZE};
    return UFF_OK;
}

void uff_firmware_main(void) {
    static const uff_storage_ops_t ops = {.read = read_slot,
                                          .sector = sector_at};
    static const uff_storage_t storage = {
        &ops, 0, {UFF_TEST_IMAGE_SIZE, 1, 255, true, true, false}};
    static const uff_partition_t part = {&storage, 0, UFF_TEST_IMAGE_SIZE, 0};
    static const uff_image_key_t key = {7, UFF_TEST_PUBLIC, false};
    static const uff_image_policy_t policy = {.vendor_id = 1,
                                              .product_id = 2,
                                              .component_id = 3,
                                              .hardware_revision = 1,
                                              .security_floor = 1,
                                              .boot_version = "1.0.0",
                                              .kind = UFF_IMAGE_APP,
                                              .execution_address = 0x10200u,
                                              .keys = &key,
                                              .key_count = 1};
    uff_image_t image;
    s_corrupt = true;
    if (uff_image_verify_slot(&policy, &part, &image) != UFF_ERR_AUTH) {
        uff_test_exit("UFF_QEMU_TAMPER_ACCEPTED\n", 2);
    }
    s_corrupt = false;
    if (uff_image_verify_slot(&policy, &part, &image) != UFF_OK ||
        uff_cortex_m_validate_entry((uint32_t)image.link_address,
                                    (uint32_t)image.link_address +
                                        image.payload_size,
                                    0x20000000u, 65536u, 512u) != UFF_OK) {
        uff_test_exit("UFF_QEMU_VALID_IMAGE_REJECTED\n", 3);
    }
    if (uff_stm32_validate_image(NULL, &part, &image) != UFF_OK) {
        uff_test_exit("UFF_QEMU_STAGED_VECTOR_REJECTED\n", 6);
    }
    s_bad_vector = true;
    if (uff_stm32_validate_image(NULL, &part, &image) != UFF_ERR_FORMAT) {
        uff_test_exit("UFF_QEMU_BAD_MSP_ACCEPTED\n", 7);
    }
    s_bad_vector = false;
    __asm__ volatile("cpsid i" ::: "memory");
    *(volatile uint32_t*)0xe000e100u = 1u;
    *(volatile uint32_t*)0xe000e200u = 1u;
    *(volatile uint32_t*)0xe000e014u = 0xffffffu;
    *(volatile uint32_t*)0xe000e010u = 5u;
    uff_cortex_m_jump((uint32_t)image.link_address);
}
