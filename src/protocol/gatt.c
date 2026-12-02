/**
 * \file            gatt.c
 * \brief           Bound a connected GATT peer to one UFF update service.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/protocol.h"

void uff_gatt_close(uff_gatt_t* link) {
    if (link) {
        if (link->service) {
            link->service->cached = false;
        }
        uff_stream_reset(&link->stream);
        link->service = NULL;
        link->att_payload = 0;
    }
}

uff_status_t uff_gatt_open(uff_gatt_t* link, uff_service_t* service,
                           uint16_t mtu, bool notifications_enabled) {
    if (!link || !service || !service->engine) {
        return UFF_ERR_ARGUMENT;
    }
    /* The first open accepts uninitialized caller storage. */
    link->service = NULL;
    uff_gatt_close(link);
    if (!notifications_enabled) {
        return UFF_ERR_ACCESS;
    }
    if (mtu < 23u || mtu > 517u) {
        return UFF_ERR_RANGE;
    }
    link->att_payload = mtu > 515u ? 512u : (uint16_t)(mtu - 3u);
    link->service = service;
    service->cached = false;
    return UFF_OK;
}

uff_status_t uff_gatt_write(uff_gatt_t* link, const uint8_t* data,
                            size_t length, uff_gatt_notify_fn notify,
                            void* context, bool* reset_after_flush) {
    if (!link || !data || !notify || !reset_after_flush) {
        return UFF_ERR_ARGUMENT;
    }
    *reset_after_flush = false;
    if (!link->service) {
        return UFF_ERR_ACCESS;
    }
    if (!length || length > link->att_payload) {
        return UFF_ERR_RANGE;
    }
    for (size_t i = 0; i < length; i++) {
        uff_frame_t frame;
        bool complete;
        uff_status_t r =
            uff_stream_feed(&link->stream, data[i], &frame, &complete);
        if (r != UFF_OK) {
            return r;
        }
        if (!complete) {
            continue;
        }
        uint8_t reply[UFF_SERVICE_REPLY_MAX];
        size_t size;
        bool reset;
        r = uff_service_dispatch(link->service, &frame, reply, sizeof(reply),
                                 &size, &reset);
        if (r != UFF_OK) {
            return r;
        }
        for (size_t offset = 0; offset < size;) {
            size_t n = size - offset;
            if (n > link->att_payload) {
                n = link->att_payload;
            }
            r = notify(context, reply + offset, n);
            if (r != UFF_OK) {
                return r;
            }
            offset += n;
        }
        *reset_after_flush = *reset_after_flush || reset;
    }
    return UFF_OK;
}
