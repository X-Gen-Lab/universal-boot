/**
 * \file            probe_app.c
 * \brief           Check CPU state from the separately linked signed payload.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "reference.h"
#include "semihost.h"

void uff_firmware_main(void) {
    uint32_t mask, control, ipsr, msp;
    __asm__ volatile("mrs %0, primask" : "=r"(mask));
    __asm__ volatile("mrs %0, control" : "=r"(control));
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    __asm__ volatile("mrs %0, msp" : "=r"(msp));
    if (mask || control || ipsr || msp < 0x20000000u || msp > 0x20010000u ||
        *(volatile const uint32_t*)0xe000ed08u != 0x10200u ||
        (*(volatile const uint32_t*)0xe000e010u & 1u) ||
        (*(volatile const uint32_t*)0xe000e100u & 1u) ||
        (*(volatile const uint32_t*)0xe000e200u & 1u)) {
        uff_test_exit("UFF_QEMU_INVALID_CPU_STATE\n", 5);
    }
    if (!uff_product_self_test() ||
        (*(volatile const uint32_t*)0xe000e010u & 3u)) {
        uff_test_exit("UFF_QEMU_APP_TIMEBASE_FAILED\n", 6);
    }
    uff_test_exit("UFF_QEMU_APP_TIMEBASE_PASS\nUFF_QEMU_SIGNED_HANDOFF_PASS\n",
                  0);
}
