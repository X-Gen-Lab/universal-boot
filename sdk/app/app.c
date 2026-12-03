/**
 * \file            app.c
 * \brief           Bind trusted application requests to the boot service.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/app.h"

uff_status_t uff_app_request_update(uff_engine_t* engine) {
    return uff_boot_request_update(engine);
}

uff_status_t uff_app_cancel_update_request(uff_engine_t* engine) {
    return uff_boot_cancel_update_request(engine);
}

uff_status_t uff_app_set_pending(uff_engine_t* engine, uint64_t transaction,
                                 uff_slot_role_t slot) {
    return uff_update_set_pending(engine, transaction, slot);
}

uff_status_t uff_app_confirm_running(uff_engine_t* engine,
                                     const uff_boot_target_t* running,
                                     bool self_test_passed) {
    if (!self_test_passed) {
        return UFF_ERR_STATE;
    }
    return uff_boot_confirm(engine, running);
}

uff_status_t uff_app_request_rollback(uff_engine_t* engine) {
    return uff_boot_request_rollback(engine);
}

uff_status_t uff_app_get_image_info(const uff_engine_t* engine,
                                    uff_image_t* image) {
    return uff_boot_get_confirmed(engine, image);
}

uff_status_t uff_app_get_status(const uff_engine_t* engine,
                                uff_update_status_t* status) {
    return uff_update_status(engine, status);
}

uff_status_t uff_app_get_last_result(const uff_engine_t* engine,
                                     uff_result_t* result) {
    if (!result) {
        return UFF_ERR_ARGUMENT;
    }
    uff_update_status_t state;
    uff_status_t status = uff_update_status(engine, &state);
    if (status == UFF_OK) {
        *result = state.last_result;
    }
    return status;
}
