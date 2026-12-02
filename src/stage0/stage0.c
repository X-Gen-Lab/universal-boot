/**
 * \file            stage0.c
 * \brief           Protected Stage 1 bank selection and confirmation.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/stage0.h"

#include <string.h>

enum { IDLE, TRIAL, RAISING_FLOOR, NONE = 255, RECORD_SIZE = 72 };

typedef struct {
    uint8_t phase;
    uint8_t confirmed;
    uint8_t pending;
    uint8_t attempts;
    uint8_t confirmed_id[UFF_IMAGE_DIGEST_SIZE];
    uint8_t pending_id[UFF_IMAGE_DIGEST_SIZE];
} selector_t;

static uff_status_t validate(const uff_stage0_t* config) {
    if (config == NULL || config->ops == NULL || config->trials == 0 ||
        config->ops->read_floor == NULL || config->ops->advance_floor == NULL ||
        config->ops->confirm_caller == NULL ||
        config->ops->validate_entry == NULL || config->ops->handoff == NULL ||
        config->image_policy.kind != UFF_IMAGE_STAGE1 ||
        config->image_policy.allow_relocatable) {
        return UFF_ERR_ARGUMENT;
    }
    const uff_partition_t* parts[] = {
        config->bank[0].slot, config->bank[1].slot, config->control.pages[0],
        config->control.pages[1]};
    uff_status_t status = uff_partitions_validate(parts, 4);
    if (status != UFF_OK) {
        return status;
    }
    for (size_t i = 0; i < 2; ++i) {
        const uff_stage0_bank_t* bank = &config->bank[i];
        if (!bank->slot->device->info.executable ||
            !bank->slot->device->info.memory_mapped ||
            (bank->slot->flags & UFF_PARTITION_STATE) != 0 ||
            bank->mapped_base > UINT64_MAX - bank->slot->size ||
            bank->entry <= bank->mapped_base ||
            bank->entry >= bank->mapped_base + bank->slot->size) {
            return UFF_ERR_LAYOUT;
        }
    }
    const uff_stage0_bank_t* a = &config->bank[0];
    const uff_stage0_bank_t* b = &config->bank[1];
    if (a->mapped_base < b->mapped_base + b->slot->size &&
        b->mapped_base < a->mapped_base + a->slot->size) {
        return UFF_ERR_LAYOUT;
    }
    return uff_state_validate(&config->control);
}

static uff_status_t load(const uff_stage0_t* config, selector_t* rec) {
    uint8_t bytes[RECORD_SIZE];
    size_t size = 0;
    uint64_t sequence = 0;
    uff_status_t status = validate(config);
    if (status != UFF_OK) {
        /* Only the journal can attest that both complete pages were erased. */
        return status == UFF_ERR_NOT_FOUND ? UFF_ERR_IO : status;
    }
    status = uff_state_load(&config->control, bytes, sizeof(bytes), &size,
                            &sequence);
    if (status != UFF_OK) {
        return status;
    }
    if (size != sizeof(bytes) || memcmp(bytes, "US01", 4) != 0 ||
        bytes[4] > RAISING_FLOOR || bytes[5] > 1 || bytes[7] > config->trials ||
        (bytes[4] == IDLE && (bytes[6] != NONE || bytes[7] != 0)) ||
        (bytes[4] != IDLE && (bytes[6] > 1 || bytes[6] == bytes[5]))) {
        return UFF_ERR_FORMAT;
    }
    rec->phase = bytes[4];
    rec->confirmed = bytes[5];
    rec->pending = bytes[6];
    rec->attempts = bytes[7];
    memcpy(rec->confirmed_id, bytes + 8, sizeof(rec->confirmed_id));
    memcpy(rec->pending_id, bytes + 40, sizeof(rec->pending_id));
    return UFF_OK;
}

static uff_status_t save(const uff_stage0_t* config, const selector_t* rec) {
    uint8_t bytes[RECORD_SIZE] = {'U', 'S', '0', '1'};
    bytes[4] = rec->phase;
    bytes[5] = rec->confirmed;
    bytes[6] = rec->pending;
    bytes[7] = rec->attempts;
    memcpy(bytes + 8, rec->confirmed_id, sizeof(rec->confirmed_id));
    memcpy(bytes + 40, rec->pending_id, sizeof(rec->pending_id));
    return uff_state_store(&config->control, bytes, sizeof(bytes));
}

static void clear_pending(selector_t* rec) {
    rec->phase = IDLE;
    rec->pending = NONE;
    rec->attempts = 0;
    memset(rec->pending_id, 0, sizeof(rec->pending_id));
}

static uff_status_t verify(const uff_stage0_t* config, uint8_t number,
                           const uff_partition_t* source, bool installed,
                           uff_image_t* image) {
    const uff_stage0_bank_t* bank = &config->bank[number];
    uff_image_policy_t policy = config->image_policy;
    uint32_t floor = 0;
    uff_status_t status = config->ops->read_floor(config->context, &floor);
    if (status != UFF_OK) {
        return status;
    }
    if (floor > policy.security_floor) {
        policy.security_floor = floor;
    }
    policy.execution_address = bank->entry;
    status = uff_image_verify_slot(&policy, source, image);
    if (status != UFF_OK) {
        return status;
    }
    if (image->security_counter > config->max_security_counter) {
        return UFF_ERR_RANGE;
    }
    if ((uint64_t)image->envelope_size != bank->entry - bank->mapped_base ||
        image->payload_size >
            bank->slot->size - (bank->entry - bank->mapped_base)) {
        return UFF_ERR_LAYOUT;
    }
    if (installed) {
        return config->ops->validate_entry(config->context, bank->entry,
                                           bank->entry + image->payload_size);
    }
    return UFF_OK;
}

static uff_status_t verify_id(const uff_stage0_t* config, uint8_t bank,
                              const uint8_t id[32], uff_image_t* image) {
    uff_status_t status =
        verify(config, bank, config->bank[bank].slot, true, image);
    if (status == UFF_OK && memcmp(image->manifest_digest, id, 32) != 0) {
        return UFF_ERR_AUTH;
    }
    return status;
}

static bool invalid_bank(uff_status_t status) {
    return status == UFF_ERR_AUTH || status == UFF_ERR_FORMAT ||
           status == UFF_ERR_COMPAT || status == UFF_ERR_ROLLBACK ||
           status == UFF_ERR_LAYOUT || status == UFF_ERR_ALIGNMENT ||
           status == UFF_ERR_RANGE || status == UFF_ERR_CAPACITY ||
           status == UFF_ERR_UNSUPPORTED;
}

static uff_status_t finish(const uff_stage0_t* config, selector_t* rec) {
    uff_image_t image;
    uff_status_t status =
        verify_id(config, rec->pending, rec->pending_id, &image);
    if (status != UFF_OK) {
        return status;
    }
    status =
        config->ops->advance_floor(config->context, image.security_counter);
    if (status != UFF_OK) {
        return status;
    }
    uint32_t floor = 0;
    status = config->ops->read_floor(config->context, &floor);
    if (status != UFF_OK) {
        return status;
    }
    if (floor != image.security_counter) {
        return UFF_ERR_ROLLBACK;
    }
    rec->confirmed = rec->pending;
    memcpy(rec->confirmed_id, rec->pending_id, sizeof(rec->confirmed_id));
    clear_pending(rec);
    return save(config, rec);
}

uff_status_t uff_stage0_provision(const uff_stage0_t* config, uint8_t bank) {
    if (bank > 1) {
        return UFF_ERR_ARGUMENT;
    }
    selector_t rec = {0};
    uff_status_t status = load(config, &rec);
    if (status != UFF_ERR_NOT_FOUND) {
        return status == UFF_OK ? UFF_ERR_STATE : status;
    }
    uff_image_t image;
    status = verify(config, bank, config->bank[bank].slot, true, &image);
    if (status != UFF_OK) {
        return status;
    }
    /* The initial root handoff also survives power loss at counter advance. */
    rec.phase = RAISING_FLOOR;
    rec.confirmed = (uint8_t)(bank ^ 1u);
    rec.pending = bank;
    memcpy(rec.pending_id, image.manifest_digest, sizeof(rec.pending_id));
    status = save(config, &rec);
    return status == UFF_OK ? finish(config, &rec) : status;
}

static uff_status_t mark_trial(const uff_stage0_t* config, selector_t* rec,
                               uint8_t bank, const uff_image_t* image) {
    /* Repeated offers must never replenish a failing image's trial budget. */
    if (rec->phase == TRIAL) {
        return memcmp(rec->pending_id, image->manifest_digest, 32) == 0
                   ? UFF_OK
                   : UFF_ERR_CONFLICT;
    }
    rec->phase = TRIAL;
    rec->pending = bank;
    rec->attempts = config->trials;
    memcpy(rec->pending_id, image->manifest_digest, sizeof(rec->pending_id));
    return save(config, rec);
}

uff_status_t uff_stage0_offer(const uff_stage0_t* config, uint8_t bank) {
    if (bank > 1) {
        return UFF_ERR_ARGUMENT;
    }
    selector_t rec;
    uff_status_t status = load(config, &rec);
    if (status != UFF_OK) {
        return status;
    }
    if (bank == rec.confirmed || rec.phase == RAISING_FLOOR) {
        return UFF_ERR_STATE;
    }
    uff_image_t image;
    status = verify(config, bank, config->bank[bank].slot, true, &image);
    return status == UFF_OK ? mark_trial(config, &rec, bank, &image) : status;
}

uff_status_t uff_stage0_boot(const uff_stage0_t* config) {
    selector_t rec;
    uff_status_t status = load(config, &rec);
    if (status != UFF_OK) {
        return status;
    }
    if (rec.phase == RAISING_FLOOR) {
        status = finish(config, &rec);
        if (status != UFF_OK) {
            return status;
        }
    }
    uint8_t selected = rec.confirmed;
    uff_image_t image;
    if (rec.phase == TRIAL) {
        status = rec.attempts == 0
                     ? UFF_ERR_STATE
                     : verify_id(config, rec.pending, rec.pending_id, &image);
        if (status == UFF_OK) {
            selected = rec.pending;
            --rec.attempts;
        } else if (rec.attempts != 0 && !invalid_bank(status)) {
            return status;
        } else {
            clear_pending(&rec);
        }
        status = save(config, &rec);
        if (status != UFF_OK) {
            return status;
        }
    }
    if (selected == rec.confirmed) {
        status = verify_id(config, selected, rec.confirmed_id, &image);
        if (status != UFF_OK) {
            return status;
        }
    }
    config->ops->handoff(config->context, image.link_address);
    return UFF_ERR_STATE;
}

uff_status_t uff_stage0_confirm(const uff_stage0_t* config, uint8_t bank) {
    if (bank > 1) {
        return UFF_ERR_ARGUMENT;
    }
    selector_t rec;
    uff_status_t status = load(config, &rec);
    if (status != UFF_OK) {
        return status;
    }
    status = config->ops->confirm_caller(config->context, bank);
    if (status != UFF_OK) {
        return status;
    }
    uff_image_t image;
    if (rec.phase == IDLE) {
        return bank == rec.confirmed
                   ? verify_id(config, bank, rec.confirmed_id, &image)
                   : UFF_ERR_STATE;
    }
    if (rec.pending != bank ||
        (rec.phase == TRIAL && rec.attempts == config->trials)) {
        return UFF_ERR_STATE;
    }
    if (rec.phase == TRIAL) {
        status = verify_id(config, bank, rec.pending_id, &image);
        if (status != UFF_OK) {
            return status;
        }
        /* This committed decision makes a reset during an OTP write resumable.
         */
        rec.phase = RAISING_FLOOR;
        status = save(config, &rec);
        if (status != UFF_OK) {
            return status;
        }
    }
    return finish(config, &rec);
}

uff_status_t uff_stage0_install(const uff_stage0_t* config,
                                const uff_partition_t* staging) {
    selector_t rec;
    uff_status_t status = load(config, &rec);
    if (status != UFF_OK) {
        return status;
    }
    const uint8_t number = (uint8_t)(rec.confirmed ^ 1u);
    const uff_partition_t* target = config->bank[number].slot;
    const uff_partition_t* parts[] = {
        config->bank[0].slot, config->bank[1].slot, config->control.pages[0],
        config->control.pages[1], staging};
    status = uff_partitions_validate(parts, 5);
    if (status != UFF_OK) {
        return status;
    }
    uff_image_t image;
    status = verify(config, number, staging, false, &image);
    if (status != UFF_OK) {
        return status;
    }
    if (rec.phase != IDLE &&
        memcmp(rec.pending_id, image.manifest_digest, 32) != 0) {
        return UFF_ERR_CONFLICT;
    }
    if (rec.phase != IDLE) {
        uff_image_t pinned;
        status = verify_id(config, number, image.manifest_digest, &pinned);
        if (status == UFF_OK) {
            return rec.phase == RAISING_FLOOR ? finish(config, &rec) : UFF_OK;
        }
        if (!invalid_bank(status)) {
            return status;
        }
    }
    if (config->ops->authorize_install == NULL) {
        return UFF_ERR_ACCESS;
    }
    status = config->ops->authorize_install(config->context, number);
    if (status != UFF_OK) {
        return status;
    }
    uint8_t block[256];
    const size_t unit = target->device->info.program_unit;
    if (unit == 0 || unit > sizeof(block)) {
        return UFF_ERR_UNSUPPORTED;
    }
    const size_t chunk = sizeof(block) - sizeof(block) % unit;
    const uint64_t total = (uint64_t)image.envelope_size + image.payload_size;
    const uint64_t pad = (unit - total % unit) % unit;
    if (total > target->size || pad > target->size - total) {
        return UFF_ERR_CAPACITY;
    }
    status = uff_partition_erase(target, 0, target->size);
    for (uint64_t offset = 0; status == UFF_OK && offset < total;) {
        size_t length =
            total - offset > chunk ? chunk : (size_t)(total - offset);
        size_t padded = length + (unit - length % unit) % unit;
        memset(block, target->device->info.erased_value, padded);
        status = uff_partition_read(staging, offset, block, length);
        if (status == UFF_OK) {
            status = uff_partition_program(target, offset, block, padded);
        }
        offset += length;
    }
    if (status == UFF_OK) {
        status = uff_partition_sync(target);
    }
    if (status != UFF_OK) {
        return status;
    }
    /* Pin the exact signed image admitted before the copy. An independently
     * valid but different image in this bank cannot complete this request. */
    uff_image_t installed;
    status = verify_id(config, number, image.manifest_digest, &installed);
    if (status != UFF_OK) {
        return status;
    }
    if (rec.phase == RAISING_FLOOR) {
        return finish(config, &rec);
    }
    return mark_trial(config, &rec, number, &image);
}
