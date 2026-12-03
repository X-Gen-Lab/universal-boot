/**
 * \file            update.c
 * \brief           Recoverable signed-image receive and transaction journal.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "internal.h"

#include <string.h>

/* Canonical LE UTX1 bytes, independent of pointer width and struct padding. */
enum { UFF_SNAPSHOT_SIZE = 216 };
static uint64_t get_le(const uint8_t* data, size_t width) {
    uint64_t result = 0;
    for (size_t i = 0; i < width; ++i) {
        result |= (uint64_t)data[i] << (8u * i);
    }
    return result;
}

static void put_le(uint8_t* data, uint64_t value, size_t width) {
    for (size_t i = 0; i < width; ++i) {
        data[i] = (uint8_t)value;
        value >>= 8;
    }
}

/* A new layout needs explicit migration before replaying a destructive step. */
static void bind_config(const uff_engine_t* e, uint8_t* data) {
    const uff_engine_config_t* c = e->config;
    const uff_partition_t* parts[3] = {e->slots[0], e->slots[1], e->scratch};
    data[0] = (uint8_t)c->strategy;
    put_le(data + 1, c->policy.kind, 2);
    put_le(data + 4, c->policy.vendor_id, 4);
    put_le(data + 8, c->policy.product_id, 4);
    put_le(data + 12, c->policy.component_id, 4);
    put_le(data + 16, c->slot_base[0], 8);
    put_le(data + 24, c->slot_base[1], 8);
    for (size_t i = 0; i < 3; ++i) {
        if (parts[i] != NULL) {
            put_le(data + 32 + i * 16, parts[i]->offset, 8);
            put_le(data + 40 + i * 16, parts[i]->size, 8);
        }
    }
}

uff_status_t uff_tx_mutation(uff_engine_t* e, uff_status_t result) {
    if (result != UFF_OK) {
        /* A failed update can leave proposed RAM fields ahead of durable media.
         */
        e->open = false;
    }
    return result;
}

uff_status_t uff_tx_save(uff_engine_t* e) {
    uff_status_t checked = uff_tx_validate_state(e);
    if (checked != UFF_OK) {
        /* RAM already describes the proposed commit. Recover its predecessor.
         */
        return uff_tx_mutation(e, checked);
    }
    uint8_t b[UFF_SNAPSHOT_SIZE] = {0};
    const uff_update_status_t* s = &e->status;
    memcpy(b, "UTX1", 4);
    bind_config(e, b + 4);
    b[84] = (uint8_t)s->phase;
    b[85] = (uint8_t)s->last_result;
    b[86] = (uint8_t)s->confirmed_slot;
    b[87] = (uint8_t)s->download_slot;
    b[88] = s->has_confirmed;
    b[89] = s->recovery_requested;
    b[90] = e->swap_step;
    put_le(b + 92, s->transaction_id, 8);
    put_le(b + 100, s->total_size, 8);
    put_le(b + 108, s->durable_offset, 8);
    put_le(b + 116, s->install_offset, 8);
    put_le(b + 124, s->attempts, 4);
    put_le(b + 128, s->security_floor, 4);
    put_le(b + 132, e->candidate_counter, 4);
    memcpy(b + 136, e->candidate_digest, UFF_IMAGE_DIGEST_SIZE);
    memcpy(b + 168, e->confirmed_digest, UFF_IMAGE_DIGEST_SIZE);
    put_le(b + 200, e->geometry_id, 8);
    put_le(b + 208, e->config->layout_revision, 4);
    put_le(b + 212, e->config->policy.hardware_revision, 4);
    return uff_tx_mutation(e, uff_state_store(&e->config->state, b, sizeof b));
}

static uff_status_t load_state(uff_engine_t* e) {
    uint8_t b[UFF_SNAPSHOT_SIZE];
    uint8_t binding[80] = {0};
    size_t length = 0;
    uint64_t seq = 0;
    uff_status_t r =
        uff_state_load(&e->config->state, b, sizeof b, &length, &seq);
    if (r == UFF_ERR_NOT_FOUND) {
        return UFF_OK;
    }
    if (r != UFF_OK) {
        return r;
    }
    bind_config(e, binding);
    if (length != sizeof b || memcmp(b, "UTX1", 4) != 0 ||
        memcmp(b + 4, binding, sizeof binding) != 0 ||
        b[84] > UFF_PHASE_RECOVERY || b[85] > UFF_RESULT_FAILED ||
        b[86] > UFF_SLOT_SECONDARY || b[87] > UFF_SLOT_SECONDARY || b[88] > 1 ||
        b[89] > 1 || b[90] > 2 || get_le(b + 200, 8) != e->geometry_id ||
        get_le(b + 208, 4) != e->config->layout_revision ||
        get_le(b + 212, 4) != e->config->policy.hardware_revision) {
        return UFF_ERR_FORMAT;
    }
    uff_update_status_t* s = &e->status;
    s->phase = (uff_phase_t)b[84];
    s->last_result = (uff_result_t)b[85];
    s->confirmed_slot = (uff_slot_role_t)b[86];
    s->download_slot = (uff_slot_role_t)b[87];
    s->has_confirmed = b[88] != 0;
    s->recovery_requested = b[89] != 0;
    e->swap_step = b[90];
    s->transaction_id = get_le(b + 92, 8);
    s->total_size = get_le(b + 100, 8);
    s->received_offset = s->durable_offset = get_le(b + 108, 8);
    s->install_offset = get_le(b + 116, 8);
    s->attempts = (uint32_t)get_le(b + 124, 4);
    s->security_floor = (uint32_t)get_le(b + 128, 4);
    e->candidate_counter = (uint32_t)get_le(b + 132, 4);
    memcpy(e->candidate_digest, b + 136, UFF_IMAGE_DIGEST_SIZE);
    memcpy(e->confirmed_digest, b + 168, UFF_IMAGE_DIGEST_SIZE);
    return uff_tx_validate_state(e);
}

uff_status_t uff_tx_check_floor(const uff_engine_t* e, uint32_t* value) {
    uint32_t minimum = e->config->policy.security_floor;
    if (e->status.security_floor > minimum) {
        minimum = e->status.security_floor;
    }
    if (e->config->floor != NULL) {
        uint32_t protected_value;
        uff_status_t r =
            e->config->floor->read(e->config->floor->context, &protected_value);
        if (r != UFF_OK) {
            return r;
        }
        if (protected_value > minimum) {
            minimum = protected_value;
        }
    }
    *value = minimum;
    return UFF_OK;
}

static bool declared(const uff_layout_t* map, const uff_partition_t* part) {
    for (size_t i = 0; i < map->partition_count; ++i) {
        if (map->partitions[i] == part) {
            return true;
        }
    }
    return false;
}

/* A layout fingerprint detects accidental geometry changes across firmware
 * versions. Security against rewriting the journal requires protected media. */
static uint64_t mix_geometry(uint64_t hash, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        hash = (hash ^ (uint8_t)value) * UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}

static uff_status_t geometry_id(uff_engine_t* e) {
    const uff_partition_t* regions[] = {e->slots[0], e->slots[1], e->scratch,
                                        e->config->state.pages[0],
                                        e->config->state.pages[1]};
    uint64_t hash = mix_geometry(UINT64_C(14695981039346656037),
                                 e->config->required_envelope_size);
    for (size_t i = 0; i < sizeof regions / sizeof regions[0]; ++i) {
        const uff_partition_t* p = regions[i];
        if ((i == 1 && e->config->strategy == UFF_INSTALL_DIRECT) ||
            (i == 2 && e->config->strategy != UFF_INSTALL_SWAP)) {
            continue;
        }
        hash = mix_geometry(hash, p == NULL ? 0 : p->size);
        if (p == NULL) {
            continue;
        }
        hash = mix_geometry(hash, p->offset);
        hash = mix_geometry(hash, p->device->info.program_unit);
        hash = mix_geometry(hash, p->device->info.erased_value);
        for (uint64_t off = 0; off < p->size;) {
            uff_sector_t sector;
            uff_status_t r = uff_partition_sector(p, off, &sector);
            if (r != UFF_OK || sector.offset != off) {
                return r != UFF_OK ? r : UFF_ERR_LAYOUT;
            }
            hash = mix_geometry(hash, sector.size);
            off += sector.size;
        }
    }
    e->geometry_id = hash;
    return UFF_OK;
}

uff_status_t uff_engine_open(uff_engine_t* e, const uff_engine_config_t* c) {
    if (e == NULL) {
        return UFF_ERR_ARGUMENT;
    }
    memset(e, 0, sizeof *e);
    if (c == NULL || c->layout == NULL || c->max_attempts == 0 ||
        (unsigned)c->strategy > UFF_INSTALL_XIP ||
        (c->floor != NULL &&
         (c->floor->read == NULL || c->floor->advance == NULL))) {
        return UFF_ERR_ARGUMENT;
    }
    int order;
    if ((c->required_envelope_size != 0 &&
         (c->required_envelope_size < UFF_IMAGE_FIXED_HEADER ||
          c->required_envelope_size > UFF_IMAGE_MAX_ENVELOPE)) ||
        (c->policy.kind != UFF_IMAGE_APP &&
         c->policy.kind != UFF_IMAGE_STAGE1) ||
        c->policy.keys == NULL || c->policy.key_count == 0 ||
        uff_semver_compare(c->policy.boot_version, "0.0.0", &order) != UFF_OK) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t r = uff_layout_validate(c->layout);
    if (r != UFF_OK) {
        return r;
    }
    if (!declared(c->layout, c->state.pages[0]) ||
        !declared(c->layout, c->state.pages[1])) {
        return UFF_ERR_LAYOUT;
    }
    r = uff_state_validate(&c->state);
    if (r != UFF_OK) {
        return r;
    }
    e->config = c;
    for (size_t i = 0; i < c->layout->slot_count; ++i) {
        const uff_slot_t* s = &c->layout->slots[i];
        if (s->role == UFF_SLOT_PRIMARY || s->role == UFF_SLOT_SECONDARY) {
            e->slots[s->role] = s->partition;
        } else if (s->role == UFF_SLOT_SCRATCH) {
            e->scratch = s->partition;
        }
    }
    r = uff_tx_validate_install(e);
    if (r == UFF_OK) {
        r = geometry_id(e);
    }
    if (r == UFF_OK) {
        r = load_state(e);
    }
    if (r == UFF_OK) {
        e->open = true;
    }
    return r;
}

uff_status_t uff_update_status(const uff_engine_t* e, uff_update_status_t* s) {
    if (e == NULL || s == NULL || !e->open) {
        return UFF_ERR_STATE;
    }
    uint32_t floor;
    uff_status_t r = uff_tx_check_floor(e, &floor);
    if (r == UFF_OK) {
        *s = e->status;
        s->security_floor = floor;
    }
    return r;
}

static uff_slot_role_t download_slot(const uff_engine_t* e) {
    switch (e->config->strategy) {
        case UFF_INSTALL_DIRECT:
            return UFF_SLOT_PRIMARY;
        case UFF_INSTALL_XIP:
            if (!e->status.has_confirmed ||
                e->status.confirmed_slot == UFF_SLOT_SECONDARY) {
                return UFF_SLOT_PRIMARY;
            }
            return UFF_SLOT_SECONDARY;
        default:
            return UFF_SLOT_SECONDARY;
    }
}

uff_slot_role_t uff_tx_execution(const uff_engine_t* e) {
    return e->config->strategy == UFF_INSTALL_XIP ? e->status.download_slot
                                                  : UFF_SLOT_PRIMARY;
}

static uff_status_t policy_for(const uff_engine_t* e, uff_slot_role_t slot,
                               uint32_t envelope, uff_image_policy_t* policy) {
    uint64_t base = e->config->slot_base[slot];
    if (e->config->required_envelope_size != 0 &&
        envelope != e->config->required_envelope_size) {
        return UFF_ERR_COMPAT;
    }
    if (UINT64_MAX - base < envelope) {
        return UFF_ERR_RANGE;
    }
    *policy = e->config->policy;
    policy->execution_address = base + envelope;
    return uff_tx_check_floor(e, &policy->security_floor);
}

static uff_status_t counter_capacity(const uff_engine_t* e,
                                     const uff_image_t* image) {
    const uff_floor_t* floor = e->config->floor;
    return floor != NULL && floor->bounded &&
                   image->security_counter > floor->maximum
               ? UFF_ERR_CAPACITY
               : UFF_OK;
}

uff_status_t uff_tx_verify(const uff_engine_t* e, uff_slot_role_t stored,
                           uff_slot_role_t executing, const uint8_t* identity,
                           uff_image_t* image) {
    if ((unsigned)stored > UFF_SLOT_SECONDARY ||
        (unsigned)executing > UFF_SLOT_SECONDARY || !e->slots[stored] ||
        !e->slots[executing]) {
        return UFF_ERR_FORMAT;
    }
    uint8_t prefix[UFF_IMAGE_FIXED_HEADER];
    uint32_t envelope;
    uff_image_policy_t policy;
    const uff_partition_t* p = e->slots[stored];
    uff_status_t r = uff_partition_read(p, 0, prefix, sizeof prefix);
    if (r == UFF_OK) {
        r = uff_image_envelope_size(prefix, sizeof prefix, &envelope);
    }
    if (r == UFF_OK) {
        r = policy_for(e, executing, envelope, &policy);
    }
    if (r == UFF_OK) {
        r = uff_image_verify_slot(&policy, p, image);
    }
    if (r == UFF_OK && identity != NULL &&
        memcmp(identity, image->manifest_digest, UFF_IMAGE_DIGEST_SIZE) != 0) {
        return UFF_ERR_AUTH;
    }
    if (r == UFF_OK) {
        r = counter_capacity(e, image);
    }
    if (r == UFF_OK && e->config->validate_entry != NULL) {
        r = e->config->validate_entry(e->config->entry_context, p, image);
    }
    return r;
}

static bool same_description(const uff_engine_t* e, const uff_image_t* image) {
    return e->status.total_size ==
               (uint64_t)image->envelope_size + image->payload_size &&
           e->candidate_counter == image->security_counter;
}

uff_status_t uff_tx_verify_candidate(const uff_engine_t* e,
                                     uff_slot_role_t stored,
                                     uff_image_t* image) {
    uff_status_t r = uff_tx_verify(e, stored, uff_tx_execution(e),
                                   e->candidate_digest, image);
    if (r == UFF_OK && !same_description(e, image)) {
        return UFF_ERR_FORMAT;
    }
    return r;
}

static uff_status_t admit(uff_engine_t* e, uint64_t id, uff_slot_role_t slot,
                          const uff_image_t* image, bool staged) {
    uff_update_status_t* s = &e->status;
    if (id == 0 || id < s->transaction_id) {
        return UFF_ERR_CONFLICT;
    }
    if (id == s->transaction_id) {
        if (memcmp(e->candidate_digest, image->manifest_digest,
                   UFF_IMAGE_DIGEST_SIZE) != 0 ||
            (s->last_result != UFF_RESULT_NONE &&
             s->last_result != UFF_RESULT_CONFIRMED)) {
            return UFF_ERR_CONFLICT;
        }
        if (!same_description(e, image)) {
            return UFF_ERR_FORMAT;
        }
        if (staged && s->phase == UFF_PHASE_DOWNLOADING) {
            s->durable_offset = s->received_offset = s->total_size;
            return uff_tx_move(e, UFF_PHASE_READY);
        }
        return UFF_OK;
    }
    if (s->phase != UFF_PHASE_IDLE && s->phase != UFF_PHASE_RECOVERY) {
        return UFF_ERR_CONFLICT;
    }
    uint64_t total = (uint64_t)image->envelope_size + image->payload_size;
    const uff_partition_t* exec =
        e->config->strategy == UFF_INSTALL_XIP ? e->slots[slot] : e->slots[0];
    if (total > e->slots[slot]->size || total > exec->size) {
        return UFF_ERR_CAPACITY;
    }
    s->transaction_id = id;
    s->download_slot = slot;
    s->total_size = total;
    s->received_offset = s->durable_offset = staged ? total : 0;
    s->install_offset = 0;
    s->attempts = 0;
    s->last_result = UFF_RESULT_NONE;
    s->recovery_requested = false;
    if (e->config->strategy == UFF_INSTALL_DIRECT) {
        s->has_confirmed = false;
    }
    e->swap_step = 0;
    e->candidate_counter = image->security_counter;
    memcpy(e->candidate_digest, image->manifest_digest, UFF_IMAGE_DIGEST_SIZE);
    return uff_tx_move(e, staged ? UFF_PHASE_READY : UFF_PHASE_DOWNLOADING);
}

uff_status_t uff_update_begin(uff_engine_t* e, uint64_t id,
                              const uint8_t* envelope, size_t length) {
    if (e == NULL || !e->open || envelope == NULL ||
        length > UFF_IMAGE_MAX_ENVELOPE) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    uff_slot_role_t slot = id != 0 && id == e->status.transaction_id
                               ? e->status.download_slot
                               : download_slot(e);
    uff_image_policy_t policy;
    uff_image_t image;
    uff_slot_role_t exec =
        e->config->strategy == UFF_INSTALL_XIP ? slot : UFF_SLOT_PRIMARY;
    uff_status_t r = policy_for(e, exec, (uint32_t)length, &policy);
    if (r == UFF_OK) {
        r = uff_image_preflight(&policy, envelope, length, &image);
    }
    if (r == UFF_OK) {
        r = counter_capacity(e, &image);
    }
    return r == UFF_OK ? admit(e, id, slot, &image, false) : r;
}

uff_status_t uff_update_set_pending(uff_engine_t* e, uint64_t id,
                                    uff_slot_role_t slot) {
    if (e == NULL || !e->open) {
        return UFF_ERR_STATE;
    }
    if (e->config->strategy == UFF_INSTALL_DIRECT) {
        return UFF_ERR_UNSUPPORTED;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    const uff_update_status_t* state = &e->status;
    if (id == 0 || id < state->transaction_id) {
        return UFF_ERR_CONFLICT;
    }
    if (id == state->transaction_id) {
        if (slot != state->download_slot ||
            (state->last_result != UFF_RESULT_NONE &&
             state->last_result != UFF_RESULT_CONFIRMED)) {
            return UFF_ERR_CONFLICT;
        }
        /* Acknowledging an accepted replay never touches a now-active slot. */
        if (state->phase != UFF_PHASE_DOWNLOADING) {
            return UFF_OK;
        }
    } else if (state->phase != UFF_PHASE_IDLE &&
               state->phase != UFF_PHASE_RECOVERY) {
        return UFF_ERR_CONFLICT;
    }
    if (slot != download_slot(e)) {
        return UFF_ERR_ACCESS;
    }
    uff_image_t image;
    uff_slot_role_t exec =
        e->config->strategy == UFF_INSTALL_XIP ? slot : UFF_SLOT_PRIMARY;
    uff_status_t r = uff_tx_mutation(e, uff_partition_sync(e->slots[slot]));
    if (r == UFF_OK) {
        r = uff_tx_verify(e, slot, exec, NULL, &image);
    }
    return r == UFF_OK ? admit(e, id, slot, &image, true) : r;
}

static uff_status_t compare_bytes(const uff_partition_t* p, uint64_t offset,
                                  const uint8_t* data, size_t len) {
    uint8_t check[UFF_UPDATE_BUFFER_SIZE];
    while (len > 0) {
        size_t n = len < sizeof check ? len : sizeof check;
        uff_status_t r = uff_partition_read(p, offset, check, n);
        if (r != UFF_OK) {
            return r;
        }
        if (memcmp(check, data, n) != 0) {
            return UFF_ERR_CONFLICT;
        }
        offset += n;
        data += n;
        len -= n;
    }
    return UFF_OK;
}

uff_status_t uff_tx_program(uff_engine_t* e, const uff_partition_t* p,
                            uint64_t offset, const uint8_t* data, size_t len) {
    uff_status_t r = uff_partition_program(p, offset, data, len);
    if (r == UFF_OK) {
        r = compare_bytes(p, offset, data, len);
        if (r == UFF_ERR_CONFLICT) {
            r = UFF_ERR_PROGRAM;
        }
    }
    return uff_tx_mutation(e, r);
}

static uff_status_t duplicate(const uff_engine_t* e, const uff_partition_t* p,
                              uint64_t off, const uint8_t* data, size_t len) {
    const uff_update_status_t* s = &e->status;
    if (len > s->received_offset - off) {
        return UFF_ERR_CONFLICT;
    }
    uint64_t disk_end = s->received_offset;
    if (disk_end != s->durable_offset) {
        disk_end -= disk_end % p->device->info.program_unit;
    }
    if (off < disk_end) {
        size_t n = disk_end - off < len ? (size_t)(disk_end - off) : len;
        uff_status_t r = compare_bytes(p, off, data, n);
        if (r != UFF_OK || n == len) {
            return r;
        }
        off += n;
        data += n;
        len -= n;
    }
    return memcmp(e->buffer + (size_t)(off - disk_end), data, len) == 0
               ? UFF_OK
               : UFF_ERR_CONFLICT;
}

/* Buffer only a partial physical program unit between transport fragments. */
static uff_status_t append(uff_engine_t* e, const uff_partition_t* p,
                           const uint8_t* data, size_t len) {
    size_t unit = p->device->info.program_unit;
    while (len > 0) {
        uint64_t offset = e->status.received_offset;
        size_t tail = (size_t)(offset % unit);
        size_t n;
        uff_status_t r = UFF_OK;
        if (tail != 0 || len < unit) {
            n = unit - tail < len ? unit - tail : len;
            memcpy(e->buffer + tail, data, n);
            if (tail + n == unit || offset + n == e->status.total_size) {
                memset(e->buffer + tail + n, p->device->info.erased_value,
                       unit - tail - n);
                r = uff_tx_program(e, p, offset - tail, e->buffer, unit);
            }
        } else {
            n = len - len % unit;
            r = uff_tx_program(e, p, offset, data, n);
        }
        if (r != UFF_OK) {
            return r;
        }
        e->status.received_offset += n;
        data += n;
        len -= n;
    }
    return UFF_OK;
}

uff_status_t uff_update_write(uff_engine_t* e, uint64_t id, uint64_t off,
                              const uint8_t* data, size_t len) {
    if (e == NULL || !e->open || data == NULL || len == 0) {
        return UFF_ERR_ARGUMENT;
    }
    uff_update_status_t* s = &e->status;
    if (id != s->transaction_id) {
        return UFF_ERR_CONFLICT;
    }
    if (s->phase != UFF_PHASE_DOWNLOADING) {
        return UFF_ERR_STATE;
    }
    if (off > s->total_size || len > s->total_size - off) {
        return UFF_ERR_RANGE;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    const uff_partition_t* p = e->slots[s->download_slot];
    if (off < s->received_offset) {
        return duplicate(e, p, off, data, len);
    }
    if (off != s->received_offset) {
        return UFF_ERR_CONFLICT;
    }
    while (len > 0) {
        uff_sector_t sector;
        uff_status_t r = uff_partition_sector(p, off, &sector);
        if (r != UFF_OK) {
            return r;
        }
        if (sector.offset != s->durable_offset) {
            return uff_tx_mutation(e, UFF_ERR_FORMAT);
        }
        if (off == s->durable_offset) {
            r = uff_tx_mutation(e, uff_partition_erase(p, off, sector.size));
            if (r != UFF_OK) {
                return r;
            }
        }
        uint64_t left = sector.size - (off - sector.offset);
        size_t n = left < len ? (size_t)left : len;
        r = append(e, p, data, n);
        if (r != UFF_OK) {
            return r;
        }
        off += n;
        data += n;
        len -= n;
        if (n == left || off == s->total_size) {
            r = uff_tx_mutation(e, uff_partition_sync(p));
            if (r != UFF_OK) {
                return r;
            }
            s->durable_offset = off;
            r = uff_tx_save(e);
            if (r != UFF_OK) {
                return r;
            }
        }
    }
    return UFF_OK;
}

uff_status_t uff_update_end(uff_engine_t* e, uint64_t id) {
    if (e == NULL || !e->open || e->status.transaction_id != id || id == 0) {
        return UFF_ERR_CONFLICT;
    }
    if (e->status.phase == UFF_PHASE_READY) {
        return UFF_OK;
    }
    if (e->status.phase != UFF_PHASE_DOWNLOADING ||
        e->status.durable_offset != e->status.total_size) {
        return UFF_ERR_STATE;
    }
    uff_image_t image;
    uff_status_t r =
        uff_tx_verify_candidate(e, e->status.download_slot, &image);
    if (r != UFF_OK) {
        return r;
    }
    return uff_tx_move(e, UFF_PHASE_READY);
}

uff_status_t uff_update_activate(uff_engine_t* e, uint64_t id) {
    if (e == NULL || !e->open || id == 0 || e->status.transaction_id != id) {
        return UFF_ERR_CONFLICT;
    }
    if (e->status.phase == UFF_PHASE_INSTALLING ||
        e->status.phase == UFF_PHASE_TRIAL ||
        e->status.phase == UFF_PHASE_CONFIRMING ||
        (e->status.phase == UFF_PHASE_IDLE &&
         e->status.last_result == UFF_RESULT_CONFIRMED)) {
        return UFF_OK;
    }
    if (e->status.phase != UFF_PHASE_READY) {
        return UFF_ERR_STATE;
    }
    uff_image_t image;
    uff_status_t r =
        uff_tx_verify_candidate(e, e->status.download_slot, &image);
    if (r != UFF_OK) {
        return r;
    }
    e->source_checked = false;
    const bool copy = e->config->strategy == UFF_INSTALL_COPY ||
                      e->config->strategy == UFF_INSTALL_SWAP;
    return uff_tx_move(e, copy ? UFF_PHASE_INSTALLING : UFF_PHASE_TRIAL);
}

uff_status_t uff_update_abort(uff_engine_t* e, uint64_t id) {
    if (e == NULL || !e->open || id == 0 || id != e->status.transaction_id) {
        return UFF_ERR_CONFLICT;
    }
    if (e->status.last_result == UFF_RESULT_ABORTED) {
        return UFF_OK;
    }
    if (e->status.phase != UFF_PHASE_READY &&
        e->status.phase != UFF_PHASE_DOWNLOADING) {
        return UFF_ERR_STATE;
    }
    e->status.last_result = UFF_RESULT_ABORTED;
    return uff_tx_move(e, e->status.has_confirmed ? UFF_PHASE_IDLE
                                                  : UFF_PHASE_RECOVERY);
}

uff_status_t uff_engine_step(uff_engine_t* e) {
    if (e == NULL || !e->open) {
        return UFF_ERR_STATE;
    }
    uff_status_t checked = uff_tx_check_live(e);
    if (checked != UFF_OK) {
        return checked;
    }
    switch (e->status.phase) {
        case UFF_PHASE_INSTALLING:
        case UFF_PHASE_REVERTING:
            return uff_tx_install_step(e);
        case UFF_PHASE_CONFIRMING:
            return uff_tx_finish_confirmation(e);
        default:
            return UFF_OK;
    }
}
