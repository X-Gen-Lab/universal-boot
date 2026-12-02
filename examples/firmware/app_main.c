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
#include "uff/app.h"

__attribute__((
    section(".uff_mailbox"))) static volatile uff_mailbox_t s_mailbox;
static uff_engine_t s_engine;
extern const uint8_t uff_vectors[];

void uff_firmware_main(void) {
    if (uff_stm32_open() != UFF_OK || s_mailbox.magic != UFF_MAIL_MAGIC ||
        s_mailbox.target.image.link_address != (uintptr_t)uff_vectors ||
        *(volatile const uint32_t*)0xe000ed08u != (uintptr_t)uff_vectors) {
        return;
    }
    if (uff_engine_open(&s_engine, &uff_board_engine) != UFF_OK) {
        return;
    }
    uff_boot_target_t running = s_mailbox.target;
    if (running.trial &&
        uff_app_confirm_running(&s_engine, &running, true) != UFF_OK) {
        return;
    }
    s_mailbox.magic = 0;
    /* A real product additionally gates confirmation on its own self-tests. */
    for (;;) {
        uff_stm32_watchdog_feed();
    }
}
