/**
 * \file            install.c
 * \brief           Power-interruptible staging copy and symmetric scratch swap.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "../update/internal.h"

#include <string.h>

static bool writable(const uff_partition_t* p) {
    return p != NULL && p->flags == UFF_PARTITION_WRITABLE &&
           p->device->info.program_unit <= UFF_UPDATE_BUFFER_SIZE;
}

uff_status_t uff_tx_validate_install(const uff_engine_t* e) {
    const uff_partition_t* a = e->slots[0];
    const uff_partition_t* b = e->slots[1];
    uff_strategy_t strategy = e->config->strategy;
    if (!writable(a) || !a->device->info.memory_mapped ||
        !a->device->info.executable) {
        return UFF_ERR_LAYOUT;
    }
    if (strategy == UFF_INSTALL_DIRECT) {
        return UFF_OK;
    }
    if (!writable(b)) {
        return UFF_ERR_LAYOUT;
    }
    if (strategy == UFF_INSTALL_XIP) {
        if (!b->device->info.memory_mapped || !b->device->info.executable) {
            return UFF_ERR_LAYOUT;
        }
        /* Fixed-link images need distinct executable mappings. A policy that
         * permits relocatable images does not waive validation of fixed ones.
         */
        uint64_t a_base = e->config->slot_base[0];
        uint64_t b_base = e->config->slot_base[1];
        if (a_base > UINT64_MAX - a->size || b_base > UINT64_MAX - b->size ||
            (a_base < b_base + b->size && b_base < a_base + a->size)) {
            return UFF_ERR_LAYOUT;
        }
        return UFF_OK;
    }
    if (strategy == UFF_INSTALL_COPY) {
        return UFF_OK;
    }
    if (!writable(e->scratch) || a->size != b->size) {
        return UFF_ERR_LAYOUT;
    }
    uint64_t off = 0;
    while (off < a->size) {
        uff_sector_t x;
        uff_sector_t y;
        uff_status_t r = uff_partition_sector(a, off, &x);
        if (r != UFF_OK) {
            return r;
        }
        r = uff_partition_sector(b, off, &y);
        if (r != UFF_OK) {
            return r;
        }
        if (x.offset != off || y.offset != off || x.size != y.size ||
            e->scratch->size < x.size ||
            x.size % e->scratch->device->info.program_unit != 0) {
            return UFF_ERR_LAYOUT;
        }
        off += x.size;
    }
    return UFF_OK;
}

/* A checkpoint always leaves the entire source for its next action intact.
 * A torn destination can therefore always be erased and copied again. */
static uff_status_t replace(uff_engine_t* e, const uff_partition_t* src,
                            uint64_t from, const uff_partition_t* dst,
                            uint64_t to, uint64_t erase_size, uint64_t count) {
    size_t unit = dst->device->info.program_unit;
    size_t chunk = sizeof e->buffer - sizeof e->buffer % unit;
    uff_status_t r =
        uff_tx_mutation(e, uff_partition_erase(dst, to, erase_size));
    if (r != UFF_OK) {
        return r;
    }
    while (count > 0) {
        size_t n = count < chunk ? (size_t)count : chunk;
        size_t programmed = n;
        r = uff_partition_read(src, from, e->buffer, n);
        if (r != UFF_OK) {
            return uff_tx_mutation(e, r);
        }
        if (n % unit != 0) {
            programmed += unit - n % unit;
            memset(e->buffer + n, dst->device->info.erased_value,
                   programmed - n);
        }
        r = uff_tx_program(e, dst, to, e->buffer, programmed);
        if (r != UFF_OK) {
            return r;
        }
        from += n;
        to += programmed;
        count -= n;
    }
    return uff_tx_mutation(e, uff_partition_sync(dst));
}

static uff_status_t installed(uff_engine_t* e) {
    uff_update_status_t* s = &e->status;
    bool reverting = s->phase == UFF_PHASE_REVERTING;
    uff_image_t image;
    uff_status_t r = reverting
                         ? uff_tx_verify(e, UFF_SLOT_PRIMARY, UFF_SLOT_PRIMARY,
                                         e->confirmed_digest, &image)
                         : uff_tx_verify_candidate(e, UFF_SLOT_PRIMARY, &image);
    if (r != UFF_OK && !uff_tx_invalid_image(r)) {
        return r;
    }
    const uff_slot_role_t previous = s->confirmed_slot;
    if (e->config->strategy == UFF_INSTALL_SWAP && s->has_confirmed) {
        s->confirmed_slot = reverting ? UFF_SLOT_PRIMARY : UFF_SLOT_SECONDARY;
    }
    if (r != UFF_OK) {
        if (!reverting) {
            r = uff_tx_fallback(e);
            if (r != UFF_OK && e->open) {
                /* A transient read of the fallback left no new checkpoint. */
                s->confirmed_slot = previous;
            }
            return r;
        }
        s->last_result = UFF_RESULT_FAILED;
        s->has_confirmed = false;
        return uff_tx_move(e, UFF_PHASE_RECOVERY);
    }
    if (reverting) {
        s->last_result = UFF_RESULT_ROLLED_BACK;
        return uff_tx_move(e, UFF_PHASE_IDLE);
    }
    return uff_tx_move(e, UFF_PHASE_TRIAL);
}

uff_status_t uff_tx_install_step(uff_engine_t* e) {
    uff_update_status_t* s = &e->status;
    const uff_partition_t* a = e->slots[0];
    const uff_partition_t* b = e->slots[1];
    bool swap = e->config->strategy == UFF_INSTALL_SWAP;
    uint64_t limit = swap ? a->size : s->total_size;
    uint64_t off = s->install_offset;
    if (off == limit) {
        return installed(e);
    }
    if (off > limit) {
        return UFF_ERR_FORMAT;
    }
    uff_sector_t sector;
    uff_status_t r = uff_partition_sector(a, off, &sector);
    if (r != UFF_OK || sector.offset != off) {
        return r != UFF_OK ? r : UFF_ERR_FORMAT;
    }
    /* Copy retains a complete staged source throughout. Reauthenticate it
     * after every reset before resuming destructive work. For swap the
     * candidate still occupies the secondary up to the first primary copy.
     * After that, the journal and scratch reunite both full images; each is
     * authenticated before trial or fallback. */
    if (!e->source_checked && s->phase == UFF_PHASE_INSTALLING &&
        (!swap || (off == 0 && e->swap_step < 2))) {
        uff_image_t image;
        r = uff_tx_verify_candidate(e, UFF_SLOT_SECONDARY, &image);
        if (r != UFF_OK && !uff_tx_invalid_image(r)) {
            return r;
        }
        if (r != UFF_OK) {
            /* A reset during the first primary erase can leave it torn even
             * though the stored swap step still says to copy from secondary. */
            if (swap && e->swap_step == 1) {
                r = replace(e, e->scratch, 0, a, 0, sector.size, sector.size);
                if (r != UFF_OK) {
                    return r;
                }
            }
            if (s->has_confirmed) {
                r = uff_tx_verify(e, UFF_SLOT_PRIMARY, UFF_SLOT_PRIMARY,
                                  e->confirmed_digest, &image);
                if (r != UFF_OK && !uff_tx_invalid_image(r)) {
                    return r;
                }
                s->has_confirmed = r == UFF_OK;
            }
            s->last_result = UFF_RESULT_FAILED;
            return uff_tx_move(e, s->has_confirmed ? UFF_PHASE_IDLE
                                                   : UFF_PHASE_RECOVERY);
        }
        e->source_checked = true;
    }
    if (!swap) {
        uint64_t n = limit - off < sector.size ? limit - off : sector.size;
        r = replace(e, b, off, a, off, sector.size, n);
        if (r == UFF_OK) {
            s->install_offset += n;
            s->has_confirmed = false;
        }
    } else {
        switch (e->swap_step) {
            case 0:
                r = replace(e, a, off, e->scratch, 0, e->scratch->size,
                            sector.size);
                break;
            case 1:
                r = replace(e, b, off, a, off, sector.size, sector.size);
                break;
            default:
                r = replace(e, e->scratch, 0, b, off, sector.size, sector.size);
                break;
        }
        if (r == UFF_OK) {
            e->swap_step = (uint8_t)((e->swap_step + 1u) % 3u);
            if (e->swap_step == 0) {
                s->install_offset += sector.size;
            }
        }
    }
    if (r == UFF_OK) {
        r = uff_tx_save(e);
    }
    return r == UFF_OK ? UFF_ERR_AGAIN : r;
}
