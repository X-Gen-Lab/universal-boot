/**
 * \file            invariant.c
 * \brief           Validate UTX1 checkpoints against their strategy and phase.
 * \author          X-Gen-Lab
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "internal.h"

#include <string.h>

/* Callers supply the verified image, transaction identity and policy evidence
 * for each operation. This table covers the persistent phase edges. */
static bool can_move(const uff_engine_t* e, uff_phase_t to) {
    const uff_phase_t from = e->status.phase;
    const bool admission = from == UFF_PHASE_IDLE || from == UFF_PHASE_RECOVERY;
    const uff_strategy_t strategy = e->config->strategy;
    const bool copy =
        strategy == UFF_INSTALL_COPY || strategy == UFF_INSTALL_SWAP;
    switch (to) {
        case UFF_PHASE_DOWNLOADING:
            return admission;
        case UFF_PHASE_READY:
            return (admission && strategy != UFF_INSTALL_DIRECT) ||
                   from == UFF_PHASE_DOWNLOADING;
        case UFF_PHASE_INSTALLING:
            return copy && from == UFF_PHASE_READY;
        case UFF_PHASE_TRIAL:
            return (from == UFF_PHASE_IDLE && !e->status.has_confirmed &&
                    e->status.download_slot == UFF_SLOT_PRIMARY) ||
                   (copy ? from == UFF_PHASE_INSTALLING
                         : from == UFF_PHASE_READY);
        case UFF_PHASE_REVERTING:
            return strategy == UFF_INSTALL_SWAP &&
                   (from == UFF_PHASE_TRIAL || from == UFF_PHASE_INSTALLING);
        case UFF_PHASE_CONFIRMING:
            return from == UFF_PHASE_TRIAL;
        case UFF_PHASE_IDLE:
        case UFF_PHASE_RECOVERY:
            switch (e->status.last_result) {
                case UFF_RESULT_ABORTED:
                    return from == UFF_PHASE_DOWNLOADING ||
                           from == UFF_PHASE_READY;
                case UFF_RESULT_CONFIRMED:
                    return to == UFF_PHASE_IDLE && from == UFF_PHASE_CONFIRMING;
                case UFF_RESULT_ROLLED_BACK:
                    return to == UFF_PHASE_IDLE &&
                           ((strategy == UFF_INSTALL_XIP &&
                             from == UFF_PHASE_TRIAL) ||
                            (strategy == UFF_INSTALL_SWAP &&
                             from == UFF_PHASE_REVERTING));
                case UFF_RESULT_FAILED:
                    return from == UFF_PHASE_INSTALLING ||
                           (to == UFF_PHASE_RECOVERY &&
                            (from == UFF_PHASE_TRIAL ||
                             from == UFF_PHASE_REVERTING ||
                             from == UFF_PHASE_CONFIRMING));
                default:
                    return false;
            }
        default:
            return false;
    }
}

static bool download_roles(const uff_engine_t* e) {
    const uff_update_status_t* s = &e->status;
    switch (e->config->strategy) {
        case UFF_INSTALL_DIRECT:
            return s->download_slot == UFF_SLOT_PRIMARY && !s->has_confirmed;
        case UFF_INSTALL_XIP:
            return s->has_confirmed ? s->download_slot != s->confirmed_slot
                                    : s->download_slot == UFF_SLOT_PRIMARY;
        default:
            return s->download_slot == UFF_SLOT_SECONDARY &&
                   (!s->has_confirmed || s->confirmed_slot == UFF_SLOT_PRIMARY);
    }
}

/* Factory enrollment always trials the preloaded primary, including on Copy
 * and Swap boards. Subsequent Copy/Swap candidates originate in secondary. */
static uint64_t install_limit(const uff_engine_t* e) {
    if (e->status.download_slot == UFF_SLOT_SECONDARY) {
        if (e->config->strategy == UFF_INSTALL_COPY) {
            return e->status.total_size;
        }
        if (e->config->strategy == UFF_INSTALL_SWAP) {
            return e->slots[UFF_SLOT_PRIMARY]->size;
        }
    }
    return 0;
}

static bool valid_phase(const uff_engine_t* e, uint64_t limit) {
    const uff_update_status_t* s = &e->status;
    const uff_strategy_t strategy = e->config->strategy;
    bool complete = s->durable_offset == s->total_size;
    bool installed =
        complete && s->install_offset == limit && e->swap_step == 0;
    switch (s->phase) {
        case UFF_PHASE_DOWNLOADING:
        case UFF_PHASE_READY:
            return (s->phase == UFF_PHASE_DOWNLOADING || complete) &&
                   s->attempts == 0 && s->install_offset == 0 &&
                   e->swap_step == 0 && download_roles(e);
        case UFF_PHASE_INSTALLING:
            return limit != 0 && complete && s->attempts == 0 &&
                   download_roles(e) &&
                   (strategy != UFF_INSTALL_COPY || !s->has_confirmed ||
                    s->install_offset == 0);
        case UFF_PHASE_TRIAL:
        case UFF_PHASE_CONFIRMING:
            if (!installed ||
                (s->phase == UFF_PHASE_CONFIRMING && s->attempts == 0)) {
                return false;
            }
            if (strategy == UFF_INSTALL_XIP) {
                return download_roles(e);
            }
            return !s->has_confirmed ||
                   (strategy == UFF_INSTALL_SWAP && limit != 0 &&
                    s->confirmed_slot == UFF_SLOT_SECONDARY);
        case UFF_PHASE_REVERTING:
            return strategy == UFF_INSTALL_SWAP && complete && limit != 0 &&
                   s->has_confirmed && s->confirmed_slot == UFF_SLOT_SECONDARY;
        case UFF_PHASE_IDLE:
        case UFF_PHASE_RECOVERY:
            if (s->has_confirmed != (s->phase == UFF_PHASE_IDLE)) {
                return false;
            }
            switch (s->last_result) {
                case UFF_RESULT_CONFIRMED:
                    return s->has_confirmed && installed && s->attempts != 0 &&
                           s->confirmed_slot == uff_tx_execution(e) &&
                           s->security_floor == e->candidate_counter &&
                           memcmp(e->confirmed_digest, e->candidate_digest,
                                  sizeof e->confirmed_digest) == 0;
                case UFF_RESULT_ROLLED_BACK:
                    return s->has_confirmed && installed &&
                           ((strategy == UFF_INSTALL_XIP &&
                             s->confirmed_slot != s->download_slot) ||
                            (strategy == UFF_INSTALL_SWAP && limit != 0 &&
                             s->confirmed_slot == UFF_SLOT_PRIMARY));
                case UFF_RESULT_ABORTED:
                    return download_roles(e) && s->attempts == 0 &&
                           s->install_offset == 0 && e->swap_step == 0;
                case UFF_RESULT_FAILED:
                    return complete &&
                           (!s->has_confirmed ||
                            (limit != 0 && s->install_offset == 0 &&
                             s->attempts == 0 &&
                             s->confirmed_slot == UFF_SLOT_PRIMARY));
                default:
                    return false;
            }
        default:
            return false;
    }
}

/* A persisted checkpoint is a sector boundary or the image/slot end. Any
 * additional RAM-only receive progress must remain inside that same sector. */
static uff_status_t check_checkpoint(const uff_partition_t* p,
                                     uint64_t committed, uint64_t cursor,
                                     uint64_t limit) {
    if (committed == limit || (committed == 0 && cursor == 0)) {
        return UFF_OK;
    }
    uff_sector_t sector;
    const uff_status_t r = uff_partition_sector(p, committed, &sector);
    if (r != UFF_OK) {
        return r;
    }
    if (sector.offset != committed ||
        (cursor != committed &&
         (cursor == limit || cursor - committed >= sector.size))) {
        return UFF_ERR_FORMAT;
    }
    return UFF_OK;
}

static uff_status_t validate_fields(const uff_engine_t* e) {
    const uff_update_status_t* s = &e->status;
    if ((unsigned)s->download_slot > UFF_SLOT_SECONDARY ||
        (unsigned)s->confirmed_slot > UFF_SLOT_SECONDARY) {
        return UFF_ERR_FORMAT;
    }
    const uff_partition_t* target = e->slots[s->download_slot];
    if (!target || (s->has_confirmed && !e->slots[s->confirmed_slot]) ||
        s->total_size > target->size || s->received_offset > s->total_size ||
        s->durable_offset > s->received_offset) {
        return UFF_ERR_FORMAT;
    }
    if (s->transaction_id == 0) {
        /* Virgin journals and a maintenance request before first enrollment. */
        static const uint8_t empty_digest[UFF_IMAGE_DIGEST_SIZE] = {0};
        bool empty =
            s->phase == UFF_PHASE_IDLE && s->last_result == UFF_RESULT_NONE &&
            s->total_size == 0 && s->install_offset == 0 && s->attempts == 0 &&
            s->security_floor == 0 && e->candidate_counter == 0 &&
            !s->has_confirmed && e->swap_step == 0 &&
            s->download_slot == UFF_SLOT_PRIMARY &&
            s->confirmed_slot == UFF_SLOT_PRIMARY &&
            memcmp(e->candidate_digest, empty_digest, sizeof empty_digest) ==
                0 &&
            memcmp(e->confirmed_digest, empty_digest, sizeof empty_digest) == 0;
        return empty ? UFF_OK : UFF_ERR_FORMAT;
    }
    const bool terminal =
        s->phase == UFF_PHASE_IDLE || s->phase == UFF_PHASE_RECOVERY;
    const uint64_t limit = install_limit(e);
    const uint32_t envelope = e->config->required_envelope_size;
    const uint64_t maximum =
        (uint64_t)UINT32_MAX + (envelope ? envelope : UFF_IMAGE_MAX_ENVELOPE);
    if (s->total_size <= UFF_IMAGE_MIN_ENVELOPE || s->total_size <= envelope ||
        s->total_size > maximum ||
        s->total_size > e->slots[uff_tx_execution(e)]->size ||
        (e->config->strategy == UFF_INSTALL_DIRECT &&
         s->download_slot != UFF_SLOT_PRIMARY) ||
        e->candidate_counter < s->security_floor || s->install_offset > limit ||
        (!terminal &&
         (s->last_result != UFF_RESULT_NONE || s->recovery_requested)) ||
        !valid_phase(e, limit)) {
        return UFF_ERR_FORMAT;
    }
    if (e->swap_step != 0) {
        /* A failed first Swap may return to its old image with scratch step 1
         * still recorded. This historical terminal state performs no replay. */
        bool replay =
            s->phase == UFF_PHASE_INSTALLING || s->phase == UFF_PHASE_REVERTING;
        bool stopped = terminal && s->last_result == UFF_RESULT_FAILED &&
                       s->install_offset == 0 && e->swap_step == 1;
        if (e->config->strategy != UFF_INSTALL_SWAP || e->swap_step > 2 ||
            s->install_offset == limit || (!replay && !stopped)) {
            return UFF_ERR_FORMAT;
        }
    }
    return UFF_OK;
}

uff_status_t uff_tx_validate_state(const uff_engine_t* e) {
    uff_status_t r = validate_fields(e);
    if (r != UFF_OK) {
        return r;
    }
    const uff_update_status_t* s = &e->status;
    const uff_partition_t* target = e->slots[s->download_slot];
    r = check_checkpoint(target, s->durable_offset, s->received_offset,
                         s->total_size);
    if (r == UFF_OK) {
        r = check_checkpoint(e->slots[UFF_SLOT_PRIMARY], s->install_offset,
                             s->install_offset, install_limit(e));
    }
    return r;
}

uff_status_t uff_tx_check_live(uff_engine_t* e) {
    /* Write and install paths query the actual sector they are about to use.
     * Loading and committing a checkpoint independently validate its geometry.
     */
    return uff_tx_mutation(e, validate_fields(e));
}

uff_status_t uff_tx_move(uff_engine_t* e, uff_phase_t to) {
    if (!can_move(e, to)) {
        return uff_tx_mutation(e, UFF_ERR_STATE);
    }
    e->status.phase = to;
    return uff_tx_save(e);
}
