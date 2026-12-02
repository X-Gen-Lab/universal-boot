/**
 * \file            ota.c
 * \brief           Application-owned OTA download into an inactive slot.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "ota.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static uff_status_t stage(uff_engine_t* e, FILE* file) {
    uff_update_status_t s;
    uff_status_t r = uff_app_get_status(e, &s);
    if (r != UFF_OK) {
        return r;
    }
    if (e->config->strategy == UFF_INSTALL_DIRECT) {
        return UFF_ERR_UNSUPPORTED;
    }
    if (s.phase != UFF_PHASE_IDLE || !s.has_confirmed || s.recovery_requested ||
        s.transaction_id == UINT64_MAX) {
        return UFF_ERR_STATE;
    }
    uff_image_t running;
    r = uff_app_get_image_info(e, &running);
    if (r != UFF_OK) {
        return r;
    }
    uff_slot_role_t slot = s.confirmed_slot == UFF_SLOT_PRIMARY
                               ? UFF_SLOT_SECONDARY
                               : UFF_SLOT_PRIMARY;
    const uff_partition_t* target = e->slots[slot];
    const uint32_t unit = target->device->info.program_unit;
    uint8_t buffer[UFF_IMAGE_MAX_ENVELOPE];
    if (!unit || sizeof(buffer) % unit) {
        return UFF_ERR_LAYOUT;
    }
    if (fread(buffer, 1, UFF_IMAGE_FIXED_HEADER, file) !=
        UFF_IMAGE_FIXED_HEADER) {
        return UFF_ERR_FORMAT;
    }
    uint32_t envelope;
    r = uff_image_envelope_size(buffer, UFF_IMAGE_FIXED_HEADER, &envelope);
    if (r != UFF_OK) {
        return r;
    }
    size_t rest = envelope - UFF_IMAGE_FIXED_HEADER;
    if (fread(buffer + UFF_IMAGE_FIXED_HEADER, 1, rest, file) != rest) {
        return UFF_ERR_FORMAT;
    }
    uff_image_policy_t policy = e->config->policy;
    uff_slot_role_t executing =
        e->config->strategy == UFF_INSTALL_XIP ? slot : UFF_SLOT_PRIMARY;
    if (e->config->slot_base[executing] > UINT64_MAX - envelope) {
        return UFF_ERR_RANGE;
    }
    policy.execution_address = e->config->slot_base[executing] + envelope;
    policy.security_floor = s.security_floor;
    uff_image_t image;
    r = uff_image_preflight(&policy, buffer, envelope, &image);
    if (r != UFF_OK) {
        return r;
    }
    uint64_t total = (uint64_t)image.payload_size + envelope;
    struct stat st;
    if (fstat(fileno(file), &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size != total || fseek(file, 0, SEEK_SET)) {
        return UFF_ERR_FORMAT;
    }
    if (total > target->size || total > e->slots[executing]->size) {
        return UFF_ERR_CAPACITY;
    }
    r = uff_partition_erase(target, 0, target->size);
    for (uint64_t off = 0; r == UFF_OK && off < total;) {
        size_t n = total - off < sizeof(buffer) ? (size_t)(total - off)
                                                : sizeof(buffer);
        if (fread(buffer, 1, n, file) != n) {
            return UFF_ERR_IO;
        }
        size_t padded = ((n + unit - 1u) / unit) * unit;
        memset(buffer + n, target->device->info.erased_value, padded - n);
        r = uff_partition_program(target, off, buffer, padded);
        off += n;
    }
    if (r == UFF_OK) {
        r = uff_partition_sync(target);
    }
    if (r == UFF_OK) {
        /* Boot re-reads the envelope and payload through its independent
         * policy. */
        r = uff_app_set_pending(e, s.transaction_id + 1, slot);
    }
    return r;
}

uff_status_t uff_native_app_ota(uff_engine_t* e, const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) {
        return UFF_ERR_IO;
    }
    uff_status_t r = stage(e, file);
    fclose(file);
    return r;
}
