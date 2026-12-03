/**
 * \file            app_main.c
 * \brief           Confirm the reference APP after its startup checks.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "reference.h"
#include "stm32_port.h"

__attribute__((
    section(".uff_mailbox"))) static volatile uff_mailbox_t s_mailbox;
static uff_engine_t s_engine;
extern const uint8_t uff_vectors[];

void uff_firmware_main(void) {
    if (uff_stm32_open() != UFF_OK ||
        uff_reference_start_app(
            &s_engine, &uff_board_engine, &s_mailbox, (uintptr_t)uff_vectors,
            *(volatile const uint32_t*)0xe000ed08u) != UFF_OK) {
        return;
    }
    s_mailbox.magic = 0;
    for (;;) {
        uff_stm32_watchdog_feed();
    }
}
