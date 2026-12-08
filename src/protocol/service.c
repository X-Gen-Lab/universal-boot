/**
 * \file            service.c
 * \brief           Logical-slot update command dispatch and transport replay.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/app.h"
#include "uff/protocol.h"
#include <string.h>

#define WRITE_MAX 1024u

static uint64_t get64(const uint8_t* p) {
    uint64_t n = 0;
    for (unsigned i = 0; i < 8; i++) {
        n |= (uint64_t)p[i] << (8u * i);
    }
    return n;
}

static void put32(uint8_t* p, uint32_t n) {
    for (unsigned i = 0; i < 4; i++) {
        p[i] = (uint8_t)(n >> (8u * i));
    }
}

static void put64(uint8_t* p, uint64_t n) {
    put32(p, (uint32_t)n);
    put32(p + 4, (uint32_t)(n >> 32));
}

static uff_status_t device_info(const uff_image_policy_t* p, uint8_t* out,
                                size_t* n) {
    if (!p->boot_version) {
        return UFF_ERR_LAYOUT;
    }
    size_t version_len = 0;
    while (version_len <= UFF_IMAGE_VERSION_MAX &&
           p->boot_version[version_len]) {
        ++version_len;
    }
    if (version_len > UFF_IMAGE_VERSION_MAX) {
        return UFF_ERR_LAYOUT;
    }
    put32(out, p->vendor_id);
    put32(out + 4, p->product_id);
    put32(out + 8, p->component_id);
    put32(out + 12, p->hardware_revision);
    memcpy(out + 16, p->boot_version, version_len);
    *n = 16u + version_len;
    return UFF_OK;
}

static uff_status_t capabilities(const uff_engine_t* e, uint8_t* out,
                                 size_t* n) {
    uff_strategy_t strategy = e->config->strategy;
    out[0] = (uint8_t)strategy;
    out[1] =
        (uint8_t)(4u | (strategy != UFF_INSTALL_DIRECT ? 1u : 0u) |
                  ((strategy == UFF_INSTALL_XIP || strategy == UFF_INSTALL_SWAP)
                       ? 2u
                       : 0u));
    out[2] = (uint8_t)(WRITE_MAX & 255u);
    out[3] = (uint8_t)(WRITE_MAX >> 8);
    put32(out + 4, e->config->max_attempts);
    uint64_t capacity = e->slots[0]->size;
    if (strategy != UFF_INSTALL_DIRECT && e->slots[1]->size < capacity) {
        capacity = e->slots[1]->size;
    }
    put64(out + 8, capacity);
    *n = 16;
    return UFF_OK;
}

static uff_status_t slot_info(const uff_engine_t* e, uint8_t role, uint8_t* out,
                              size_t* n) {
    if (role > UFF_SLOT_SCRATCH) {
        return UFF_ERR_ARGUMENT;
    }
    const uff_partition_t* partition = NULL;
    uff_status_t status =
        uff_slot_find(e->config->layout, (uff_slot_role_t)role, &partition);
    if (status != UFF_OK) {
        return status;
    }
    out[0] = role;
    out[1] = (partition->flags & UFF_PARTITION_WRITABLE) != 0u ? 1u : 0u;
    put32(out + 2, partition->device->info.program_unit);
    put64(out + 6, partition->size);
    *n = 14;
    return UFF_OK;
}

static uff_status_t send_status(const uff_engine_t* e, uint8_t* out,
                                size_t* n) {
    uff_update_status_t s;
    uff_status_t r = uff_update_status(e, &s);
    if (r != UFF_OK) {
        return r;
    }
    out[0] = (uint8_t)s.phase;
    out[1] = (uint8_t)s.last_result;
    out[2] = s.has_confirmed ? (uint8_t)s.confirmed_slot : UINT8_MAX;
    out[3] = (uint8_t)s.download_slot;
    put32(out + 4, s.attempts);
    put32(out + 8, s.security_floor);
    put64(out + 12, s.transaction_id);
    put64(out + 20, s.total_size);
    put64(out + 28, s.received_offset);
    put64(out + 36, s.durable_offset);
    put64(out + 44, s.install_offset);
    memcpy(out + 52, e->candidate_digest, 32);
    memcpy(out + 84, e->confirmed_digest, 32);
    *n = 116;
    return UFF_OK;
}

static uff_status_t image_info(const uff_engine_t* e, uint8_t* out, size_t* n) {
    uff_image_t image;
    uff_status_t r = uff_app_get_image_info(e, &image);
    if (r != UFF_OK) {
        return r;
    }
    size_t version_len = strlen(image.version);
    put32(out, image.security_counter);
    memcpy(out + 4, image.manifest_digest, 32);
    memcpy(out + 36, image.payload_digest, 32);
    memcpy(out + 68, image.version, version_len);
    *n = 68u + version_len;
    return UFF_OK;
}

/* A reset request names one activation. The persisted trial debit fences
 * delayed duplicates across device resets; ordinary watchdog/power resets
 * are independent platform events. */
static bool pending_reset(const uff_update_status_t* state) {
    return state->phase == UFF_PHASE_INSTALLING ||
           (state->phase == UFF_PHASE_TRIAL && state->attempts == 0);
}

static uff_status_t run(uff_service_t* s, const uff_frame_t* f, uint8_t* out,
                        size_t* n, bool* reboot, const uint8_t* uid,
                        size_t uid_size) {
    uff_engine_t* e = s->engine;
    uff_update_status_t state;
    const uint8_t* p = f->body;
    size_t size = f->body_size;
    if (f->command >= UFF_CMD_BEGIN && f->command <= UFF_CMD_REBOOT) {
        if (size < 8u) {
            return UFF_ERR_FORMAT;
        }
        uint64_t transaction = get64(p);
        if (!s->authorize ||
            !s->authorize(s->context, (uff_command_t)f->command, transaction)) {
            return UFF_ERR_ACCESS;
        }
        if (f->command == UFF_CMD_BEGIN) {
            if (size <= 8u) {
                return UFF_ERR_FORMAT;
            }
            return uff_update_begin(e, transaction, p + 8, size - 8u);
        }
        if (f->command == UFF_CMD_WRITE) {
            if (size <= 16u || size - 16u > WRITE_MAX) {
                return UFF_ERR_FORMAT;
            }
            uff_status_t r = uff_update_write(e, transaction, get64(p + 8),
                                              p + 16, size - 16u);
            if (r != UFF_OK) {
                return r;
            }
            r = uff_update_status(e, &state);
            if (r == UFF_OK) {
                put64(out, state.received_offset);
                put64(out + 8, state.durable_offset);
                *n = 16;
            }
            return r;
        }
        if (size != 8u) {
            return UFF_ERR_FORMAT;
        }
        switch (f->command) {
            case UFF_CMD_END:
                return uff_update_end(e, transaction);
            case UFF_CMD_ACTIVATE:
                return uff_update_activate(e, transaction);
            case UFF_CMD_ABORT:
                return uff_update_abort(e, transaction);
            default: {
                uff_status_t r = uff_update_status(e, &state);
                if (r != UFF_OK) {
                    return r;
                }
                if (transaction != state.transaction_id) {
                    return UFF_ERR_CONFLICT;
                }
                *reboot = pending_reset(&state);
                return UFF_OK;
            }
        }
    }
    if (f->command == UFF_CMD_SLOT_INFO) {
        return size == 1u ? slot_info(e, p[0], out, n) : UFF_ERR_FORMAT;
    }
    if (size != 0u) {
        return UFF_ERR_FORMAT;
    }
    switch (f->command) {
        case UFF_CMD_DEVICE_UID:
            if (!uid || !uid_size || uid_size > UFF_DEVICE_UID_MAX) {
                return UFF_ERR_UNSUPPORTED;
            }
            memcpy(out, uid, uid_size);
            *n = uid_size;
            return UFF_OK;
        case UFF_CMD_DEVICE_INFO:
            return device_info(&e->config->policy, out, n);
        case UFF_CMD_CAPABILITIES:
            return capabilities(e, out, n);
        case UFF_CMD_STATUS:
            return send_status(e, out, n);
        case UFF_CMD_RESULT: {
            uff_status_t r = uff_update_status(e, &state);
            if (r == UFF_OK) {
                out[0] = (uint8_t)state.last_result;
                put64(out + 1, state.transaction_id);
                *n = 9;
            }
            return r;
        }
        case UFF_CMD_IMAGE_INFO:
            return image_info(e, out, n);
        default:
            return UFF_ERR_UNSUPPORTED;
    }
}

uff_status_t uff_service_init(uff_service_t* service, uff_engine_t* engine,
                              uff_authorize_fn authorize, void* context) {
    if (!service || !engine || !engine->open) {
        return UFF_ERR_ARGUMENT;
    }
    memset(service, 0, sizeof(*service));
    service->engine = engine;
    service->authorize = authorize;
    service->context = context;
    return UFF_OK;
}

uff_status_t uff_service_dispatch(uff_service_t* service,
                                  const uff_frame_t* request, uint8_t* output,
                                  size_t capacity, size_t* written,
                                  bool* reset_after_tx) {
    return uff_service_dispatch_with_uid(service, request, output, capacity,
                                         written, reset_after_tx, NULL, 0);
}

uff_status_t uff_service_dispatch_with_uid(
    uff_service_t* service, const uff_frame_t* request, uint8_t* output,
    size_t capacity, size_t* written, bool* reset_after_tx, const uint8_t* uid,
    size_t uid_size) {
    if (!service || !service->engine || !request || !output || !written ||
        !reset_after_tx || (!request->body && request->body_size)) {
        return UFF_ERR_ARGUMENT;
    }
    *reset_after_tx = false;
    *written = 0;
    if (capacity < UFF_SERVICE_REPLY_MAX ||
        request->body_size > UFF_WIRE_BODY_MAX) {
        return UFF_ERR_CAPACITY;
    }
    if ((request->command & UFF_WIRE_RESPONSE) != 0u || !request->command) {
        return UFF_ERR_FORMAT;
    }
    bool reused = service->cached && service->last_id == request->request_id;
    bool same =
        reused && service->last_command == request->command &&
        service->last_size == request->body_size &&
        (!request->body_size ||
         !memcmp(service->last_body, request->body, request->body_size));
    if (same && !service->last_reset_requested) {
        memcpy(output, service->reply, service->reply_size);
        *written = service->reply_size;
        return UFF_OK;
    }
    /* An acknowledged reset is still conditional on transport drain, the
     * current maintenance grant and the persistent unconsumed trial. */
    uint8_t body[UFF_SERVICE_REPLY_MAX - UFF_WIRE_HEADER_SIZE - 4u];
    size_t size = 0;
    uff_status_t result = reused && !same
                              ? UFF_ERR_CONFLICT
                              : run(service, request, body + 4, &size,
                                    reset_after_tx, uid, uid_size);
    put32(body, (uint32_t)(int32_t)result);
    uff_frame_t reply = {(uint8_t)(request->command | UFF_WIRE_RESPONSE),
                         request->request_id, body, 4u + size};
    uff_status_t status = uff_frame_encode(&reply, output, capacity, written);
    if (status == UFF_OK && !reused) {
        service->cached = true;
        service->last_reset_requested = *reset_after_tx;
        service->last_id = request->request_id;
        service->last_command = request->command;
        service->last_size = request->body_size;
        if (request->body_size) {
            memcpy(service->last_body, request->body, request->body_size);
        }
        service->reply_size = *written;
        memcpy(service->reply, output, *written);
    }
    return status;
}
