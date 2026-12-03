/**
 * \file            app.h
 * \brief           Application-side lifecycle operations for a trusted port.
 * \author          X-Gen-Lab
 */
#ifndef UFF_APP_H
#define UFF_APP_H

#include "uff/boot.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Request boot maintenance and let the caller enter a safe state and reset. */
uff_status_t uff_app_request_update(uff_engine_t* engine);
/** Withdraw the local request before admission, subject to the Boot contract.
 */
uff_status_t uff_app_cancel_update_request(uff_engine_t* engine);
/** Submit an application-downloaded slot for independent boot verification. */
uff_status_t uff_app_set_pending(uff_engine_t* engine, uint64_t transaction,
                                 uff_slot_role_t slot);
/** Confirm only the platform-retained boot handoff after product self-tests. */
uff_status_t uff_app_confirm_running(uff_engine_t* engine,
                                     const uff_boot_target_t* running,
                                     bool self_test_passed);
/** Ask a capable strategy to revert the current trial. */
uff_status_t uff_app_request_rollback(uff_engine_t* engine);
/** Return the independently authenticated confirmed image. */
uff_status_t uff_app_get_image_info(const uff_engine_t* engine,
                                    uff_image_t* image);
/** Read independent download, install, trial and final result fields. */
uff_status_t uff_app_get_status(const uff_engine_t* engine,
                                uff_update_status_t* status);
/** Return the latest persisted lifecycle outcome. */
uff_status_t uff_app_get_last_result(const uff_engine_t* engine,
                                     uff_result_t* result);

#ifdef __cplusplus
}
#endif
#endif
