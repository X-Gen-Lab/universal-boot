/**
 * \file            maintenance.c
 * \brief           Offer a bounded physical maintenance window before boot.
 * \author          X-Gen-Lab
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "reference.h"
#include "stm32_port.h"

/* The reference timer ticks every 10 ms. UART is still closed here. */
#define UFF_MAINTENANCE_WINDOW_TICKS 500u

uff_status_t uff_reference_maintenance(uff_engine_t* engine, bool* admitted) {
    if (!engine->status.recovery_requested ||
        engine->status.phase != UFF_PHASE_IDLE ||
        !engine->status.has_confirmed) {
        return UFF_OK;
    }
    /* A reset while waiting must leave the verified old APP bootable. */
    uff_status_t result = uff_boot_cancel_update_request(engine);
    if (result != UFF_OK) {
        /* Retry transient reads on reset. Keep physical repair available for
         * a rejected image or an operator who already owns this boot. */
        if (!engine->open ||
            (!*admitted && (result == UFF_ERR_IO || result == UFF_ERR_AGAIN))) {
            return result;
        }
        return UFF_OK;
    }
    if (*admitted) {
        return UFF_OK;
    }

    uff_stm32_ticks_start();
    unsigned elapsed = 0;
    while (elapsed < UFF_MAINTENANCE_WINDOW_TICKS) {
        if (uff_stm32_tick()) {
            ++elapsed;
            uff_stm32_watchdog_feed();
            if (uff_stm32_maintenance()) {
                *admitted = true;
                break;
            }
        }
    }
    uff_stm32_ticks_stop();
    return UFF_OK;
}
