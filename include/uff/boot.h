/**
 * \file            boot.h
 * \brief           Verified boot decisions and running application identity.
 * \author          X-Gen-Lab
 */
#ifndef UFF_BOOT_H
#define UFF_BOOT_H

#include "uff/update.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Boot handoff retained by the trusted platform for the running application.
 */
typedef struct {
    uff_slot_role_t slot;
    uint64_t transaction_id;
    bool trial;
    uff_image_t image;
} uff_boot_target_t;

/**
 * \brief           Authenticate an execution slot and persist trial debit.
 * \details         AGAIN requires an engine step. NOT_FOUND or STATE means
 *                  use the independent rescue service. On any error the
 *                  platform must not jump; target is published on success.
 */
uff_status_t uff_boot_select(uff_engine_t* engine, uff_boot_target_t* target);

/**
 * \brief           Enroll a signed preloaded primary on a virgin device.
 * \details         Only the trusted factory entry point may invoke this.
 *                  It schedules a trial; the application must still confirm.
 */
uff_status_t uff_boot_enroll_factory(uff_engine_t* engine,
                                     uint64_t transaction_id);

/** Re-authenticate the confirmed image without consuming a trial attempt. */
uff_status_t uff_boot_get_confirmed(const uff_engine_t* engine,
                                    uff_image_t* image);

/** Confirm only after the running application passes product self-tests. */
uff_status_t uff_boot_confirm(uff_engine_t* engine,
                              const uff_boot_target_t* running);

/** Revert a trial to the previously confirmed image where the strategy allows.
 */
uff_status_t uff_boot_request_rollback(uff_engine_t* engine);

/** Persist the request for the independent update service before reset. */
uff_status_t uff_boot_request_update(uff_engine_t* engine);

/**
 * \brief           Withdraw an unclaimed request at the trusted local port.
 * \details         Requires an open IDLE engine. With a pending request,
 *                  authenticate the confirmed slot before clearing the flag.
 *                  An already cleared IDLE request succeeds without a write.
 *                  Serialize with admission and reopen after a mutation error.
 *                  A normal boot selection still authenticates the handoff.
 */
uff_status_t uff_boot_cancel_update_request(uff_engine_t* engine);

#ifdef __cplusplus
}
#endif
#endif
