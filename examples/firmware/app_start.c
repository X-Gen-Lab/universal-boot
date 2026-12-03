/**
 * \file            app_start.c
 * \brief           Bind the board handoff and product checks to confirmation.
 * \author          X-Gen-Lab
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "reference.h"
#include "uff/app.h"

uff_status_t uff_reference_start_app(uff_engine_t* engine,
                                     const uff_engine_config_t* config,
                                     const volatile uff_mailbox_t* mailbox,
                                     uintptr_t vectors,
                                     uintptr_t active_vectors) {
    if (mailbox->magic != UFF_MAIL_MAGIC || active_vectors != vectors ||
        mailbox->target.image.link_address != vectors) {
        return UFF_ERR_STATE;
    }
    uff_status_t result = uff_engine_open(engine, config);
    if (result != UFF_OK) {
        return result;
    }
    uff_boot_target_t running = mailbox->target;
    if (!running.trial) {
        return UFF_OK;
    }
    return uff_app_confirm_running(engine, &running, uff_product_self_test());
}
