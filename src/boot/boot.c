/**
 * \file            boot.c
 * \brief           Verified trial, confirmation, rollback and recovery.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "../update/internal.h"

#include <string.h>

uff_status_t uff_boot_enroll_factory(uff_engine_t* e, uint64_t id) {
    if (e == NULL || !e->open || id == 0) {
        return UFF_ERR_ARGUMENT;
    }
    if (e->status.transaction_id != 0 || e->status.has_confirmed ||
        e->status.phase != UFF_PHASE_IDLE) {
        return UFF_ERR_STATE;
    }
    uff_image_t image;
    uff_status_t r =
        uff_tx_verify(e, UFF_SLOT_PRIMARY, UFF_SLOT_PRIMARY, NULL, &image);
    if (r != UFF_OK) {
        return r;
    }
    uff_update_status_t* s = &e->status;
    s->transaction_id = id;
    s->download_slot = UFF_SLOT_PRIMARY;
    s->total_size = (uint64_t)image.envelope_size + image.payload_size;
    s->durable_offset = s->received_offset = s->total_size;
    s->recovery_requested = false;
    e->candidate_counter = image.security_counter;
    memcpy(e->candidate_digest, image.manifest_digest, UFF_IMAGE_DIGEST_SIZE);
    return uff_tx_move(e, UFF_PHASE_TRIAL);
}

bool uff_tx_invalid_image(uff_status_t r) {
    switch (r) {
        case UFF_ERR_FORMAT:
        case UFF_ERR_AUTH:
        case UFF_ERR_COMPAT:
        case UFF_ERR_ROLLBACK:
        case UFF_ERR_RANGE:
        case UFF_ERR_CAPACITY:
        case UFF_ERR_UNSUPPORTED:
            return true;
        default:
            return false;
    }
}

uff_status_t uff_boot_get_confirmed(const uff_engine_t* e, uff_image_t* image) {
    if (e == NULL || !e->open || image == NULL) {
        return UFF_ERR_ARGUMENT;
    }
    const uff_update_status_t* s = &e->status;
    if (!s->has_confirmed) {
        return UFF_ERR_NOT_FOUND;
    }
    if (s->phase == UFF_PHASE_INSTALLING || s->phase == UFF_PHASE_REVERTING) {
        return UFF_ERR_STATE;
    }
    uff_slot_role_t exec = e->config->strategy == UFF_INSTALL_XIP
                               ? s->confirmed_slot
                               : UFF_SLOT_PRIMARY;
    uff_image_t verified;
    uff_status_t r =
        s->phase == UFF_PHASE_IDLE && s->last_result == UFF_RESULT_CONFIRMED
            ? uff_tx_verify_candidate(e, s->confirmed_slot, &verified)
            : uff_tx_verify(e, s->confirmed_slot, exec, e->confirmed_digest,
                            &verified);
    if (r == UFF_OK) {
        *image = verified;
    }
    return r;
}

uff_status_t uff_tx_fallback(uff_engine_t* e) {
    uff_update_status_t* s = &e->status;
    bool can_revert = e->config->strategy == UFF_INSTALL_SWAP ||
                      e->config->strategy == UFF_INSTALL_XIP;
    if (can_revert && s->has_confirmed) {
        uff_image_t old;
        uff_slot_role_t exec = e->config->strategy == UFF_INSTALL_SWAP
                                   ? UFF_SLOT_PRIMARY
                                   : s->confirmed_slot;
        uff_status_t r = uff_tx_verify(e, s->confirmed_slot, exec,
                                       e->confirmed_digest, &old);
        if (r == UFF_OK) {
            if (e->config->strategy == UFF_INSTALL_SWAP) {
                /* The former primary was moved to the secondary in full. */
                if (s->confirmed_slot != UFF_SLOT_SECONDARY) {
                    return UFF_ERR_STATE;
                }
                s->install_offset = 0;
                e->swap_step = 0;
                return uff_tx_move(e, UFF_PHASE_REVERTING);
            }
            s->last_result = UFF_RESULT_ROLLED_BACK;
            return uff_tx_move(e, UFF_PHASE_IDLE);
        }
        if (!uff_tx_invalid_image(r)) {
            return r;
        }
    }
    s->has_confirmed = false;
    s->last_result = UFF_RESULT_FAILED;
    return uff_tx_move(e, UFF_PHASE_RECOVERY);
}

uff_status_t uff_boot_request_rollback(uff_engine_t* e) {
    if (e == NULL || !e->open) {
        return UFF_ERR_STATE;
    }
    if (e->config->strategy != UFF_INSTALL_XIP &&
        e->config->strategy != UFF_INSTALL_SWAP) {
        return UFF_ERR_UNSUPPORTED;
    }
    if (e->status.phase == UFF_PHASE_REVERTING ||
        (e->status.phase == UFF_PHASE_IDLE &&
         e->status.last_result == UFF_RESULT_ROLLED_BACK)) {
        return UFF_OK;
    }
    if (e->status.phase != UFF_PHASE_TRIAL || !e->status.has_confirmed) {
        return UFF_ERR_STATE;
    }
    return uff_tx_fallback(e);
}

uff_status_t uff_boot_select(uff_engine_t* e, uff_boot_target_t* out) {
    if (e == NULL || !e->open || out == NULL) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    const uff_update_status_t* s = &e->status;
    if (s->phase == UFF_PHASE_INSTALLING || s->phase == UFF_PHASE_REVERTING ||
        s->phase == UFF_PHASE_CONFIRMING) {
        return UFF_ERR_AGAIN;
    }
    if (s->recovery_requested || s->phase == UFF_PHASE_RECOVERY) {
        return UFF_ERR_STATE;
    }
    uff_boot_target_t next;
    next.transaction_id = s->transaction_id;
    next.trial = s->phase == UFF_PHASE_TRIAL;
    if (next.trial) {
        next.slot = uff_tx_execution(e);
        uff_status_t r = UFF_ERR_STATE;
        if (s->attempts < e->config->max_attempts) {
            r = uff_tx_verify_candidate(e, next.slot, &next.image);
            if (r == UFF_OK) {
                ++e->status.attempts;
                r = uff_tx_save(e);
                if (r == UFF_OK) {
                    *out = next;
                }
                return r;
            }
            if (!uff_tx_invalid_image(r)) {
                return r;
            }
        }
        r = uff_tx_fallback(e);
        return r == UFF_OK ? UFF_ERR_AGAIN : r;
    }
    next.slot = s->confirmed_slot;
    uff_status_t r = uff_boot_get_confirmed(e, &next.image);
    if (r == UFF_OK) {
        *out = next;
    }
    return r;
}

uff_status_t uff_tx_finish_confirmation(uff_engine_t* e) {
    uff_image_t image;
    uff_slot_role_t exec = uff_tx_execution(e);
    uff_status_t r = uff_tx_verify_candidate(e, exec, &image);
    if (r != UFF_OK) {
        if (uff_tx_invalid_image(r)) {
            /* The irreversible floor might already have advanced. No trial
             * rollback may be assumed safe after entering CONFIRMING. */
            e->status.has_confirmed = false;
            e->status.last_result = UFF_RESULT_FAILED;
            uff_status_t saved = uff_tx_move(e, UFF_PHASE_RECOVERY);
            if (saved != UFF_OK) {
                return saved;
            }
        }
        return r;
    }
    const uff_floor_t* floor = e->config->floor;
    if (floor != NULL) {
        /* Read the protected counter itself, not the combined software floor.
         * A product minimum alone does not make that value irreversible. */
        uint32_t current;
        r = floor->read(floor->context, &current);
        if (r != UFF_OK || current > image.security_counter) {
            return r != UFF_OK ? r : UFF_ERR_ROLLBACK;
        }
        if (current < image.security_counter) {
            r = floor->advance(floor->context, image.security_counter);
            if (r != UFF_OK) {
                return uff_tx_mutation(e, r);
            }
            r = floor->read(floor->context, &current);
            if (r != UFF_OK || current != image.security_counter) {
                return uff_tx_mutation(e, r != UFF_OK ? r : UFF_ERR_IO);
            }
        }
    }
    e->status.security_floor = image.security_counter;
    e->status.has_confirmed = true;
    e->status.confirmed_slot = exec;
    e->status.last_result = UFF_RESULT_CONFIRMED;
    memcpy(e->confirmed_digest, e->candidate_digest, UFF_IMAGE_DIGEST_SIZE);
    return uff_tx_move(e, UFF_PHASE_IDLE);
}

uff_status_t uff_boot_confirm(uff_engine_t* e, const uff_boot_target_t* run) {
    if (e == NULL || !e->open || run == NULL || !run->trial ||
        run->transaction_id != e->status.transaction_id ||
        run->slot != uff_tx_execution(e) ||
        memcmp(run->image.manifest_digest, e->candidate_digest,
               UFF_IMAGE_DIGEST_SIZE) != 0) {
        return UFF_ERR_CONFLICT;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    if (e->status.phase == UFF_PHASE_IDLE &&
        e->status.last_result == UFF_RESULT_CONFIRMED) {
        return UFF_OK;
    }
    if (e->status.phase == UFF_PHASE_TRIAL && e->status.attempts > 0) {
        uff_status_t r = uff_tx_move(e, UFF_PHASE_CONFIRMING);
        if (r != UFF_OK) {
            return r;
        }
    }
    if (e->status.phase != UFF_PHASE_CONFIRMING) {
        return UFF_ERR_STATE;
    }
    return uff_tx_finish_confirmation(e);
}

uff_status_t uff_boot_request_update(uff_engine_t* e) {
    if (e == NULL || !e->open) {
        return UFF_ERR_STATE;
    }
    if (e->status.phase != UFF_PHASE_IDLE &&
        e->status.phase != UFF_PHASE_RECOVERY) {
        return UFF_ERR_STATE;
    }
    if (e->status.recovery_requested) {
        return UFF_OK;
    }
    e->status.recovery_requested = true;
    return uff_tx_save(e);
}

uff_status_t uff_boot_cancel_update_request(uff_engine_t* e) {
    if (e == NULL || !e->open || e->status.phase != UFF_PHASE_IDLE) {
        return UFF_ERR_STATE;
    }
    if (!e->status.recovery_requested) {
        return UFF_OK;
    }
    uff_image_t confirmed;
    uff_status_t result = uff_boot_get_confirmed(e, &confirmed);
    if (result != UFF_OK) {
        return result;
    }
    e->status.recovery_requested = false;
    return uff_tx_save(e);
}
