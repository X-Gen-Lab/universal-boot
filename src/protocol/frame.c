/**
 * \file            frame.c
 * \brief           UFF wire framing and incremental transport decoding.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/protocol.h"
#include <string.h>

static const uint8_t s_magic[] = {'U', 'F', 'F', '1'};

static uint16_t read16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read32(const uint8_t* p) {
    return (uint32_t)read16(p) | ((uint32_t)read16(p + 2) << 16);
}

static void write16(uint8_t* p, uint16_t n) {
    p[0] = (uint8_t)n;
    p[1] = (uint8_t)(n >> 8);
}

static void write32(uint8_t* p, uint32_t n) {
    write16(p, (uint16_t)n);
    write16(p + 2, (uint16_t)(n >> 16));
}

/* IEEE CRC-32, reflected, initial and final XOR 0xffffffff. */
static uint32_t wire_crc(const uint8_t* p, size_t length) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; i++) {
        crc ^= p[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            uint32_t low = crc & 1u;
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & (0u - low));
        }
    }
    return ~crc;
}

uff_status_t uff_frame_encode(const uff_frame_t* frame, uint8_t* output,
                              size_t capacity, size_t* written) {
    if (!frame || !output || !written || (!frame->body && frame->body_size)) {
        return UFF_ERR_ARGUMENT;
    }
    if (frame->body_size > UFF_WIRE_BODY_MAX) {
        return UFF_ERR_RANGE;
    }
    size_t end = UFF_WIRE_HEADER_SIZE + frame->body_size;
    if (capacity < end + 4u) {
        return UFF_ERR_CAPACITY;
    }
    memcpy(output, s_magic, 4);
    output[4] = frame->command;
    output[5] = 0;
    write16(output + 6, (uint16_t)frame->body_size);
    write32(output + 8, frame->request_id);
    if (frame->body_size) {
        memcpy(output + UFF_WIRE_HEADER_SIZE, frame->body, frame->body_size);
    }
    write32(output + end, wire_crc(output, end));
    *written = end + 4u;
    return UFF_OK;
}

uff_status_t uff_frame_decode(const uint8_t* bytes, size_t length,
                              uff_frame_t* frame) {
    if (!bytes || !frame) {
        return UFF_ERR_ARGUMENT;
    }
    if (length < UFF_WIRE_HEADER_SIZE + 4u || length > UFF_WIRE_FRAME_MAX ||
        memcmp(bytes, s_magic, 4) || bytes[5]) {
        return UFF_ERR_FORMAT;
    }
    size_t body_size = read16(bytes + 6);
    size_t end = UFF_WIRE_HEADER_SIZE + body_size;
    if (length != end + 4u || read32(bytes + end) != wire_crc(bytes, end)) {
        return UFF_ERR_FORMAT;
    }
    frame->command = bytes[4];
    frame->request_id = read32(bytes + 8);
    frame->body = bytes + UFF_WIRE_HEADER_SIZE;
    frame->body_size = body_size;
    return UFF_OK;
}

uff_status_t uff_stream_feed(uff_stream_t* stream, uint8_t byte,
                             uff_frame_t* frame, bool* complete) {
    if (!stream || !frame || !complete) {
        return UFF_ERR_ARGUMENT;
    }
    *complete = false;
    if (stream->used < 4u && byte != s_magic[stream->used]) {
        stream->used = byte == s_magic[0] ? 1u : 0u;
        if (stream->used) {
            stream->bytes[0] = byte;
        }
        return UFF_OK;
    }
    if (stream->used >= sizeof(stream->bytes)) {
        stream->used = 0;
        return UFF_ERR_FORMAT;
    }
    stream->bytes[stream->used++] = byte;
    if (stream->used < UFF_WIRE_HEADER_SIZE) {
        return UFF_OK;
    }
    size_t want = UFF_WIRE_HEADER_SIZE + (size_t)read16(stream->bytes + 6) + 4u;
    if (want > sizeof(stream->bytes) || stream->bytes[5]) {
        stream->used = 0;
        return UFF_ERR_FORMAT;
    }
    if (stream->used < want) {
        return UFF_OK;
    }
    stream->used = 0;
    uff_status_t status = uff_frame_decode(stream->bytes, want, frame);
    *complete = status == UFF_OK;
    return status;
}

void uff_stream_reset(uff_stream_t* stream) {
    if (stream) {
        stream->used = 0;
    }
}

static size_t dlc_bytes(size_t n) {
    static const uint8_t sizes[] = {12, 16, 20, 24, 32, 48, 64};
    if (n <= 8u) {
        return n;
    }
    for (size_t i = 0; i < sizeof(sizes); i++) {
        if (n <= sizes[i]) {
            return sizes[i];
        }
    }
    return 0;
}

uff_status_t uff_can_fragment(const uint8_t* frame, size_t length,
                              size_t offset, uint8_t tag, size_t mtu,
                              uint8_t* data, size_t* data_size,
                              size_t* next_offset) {
    if (!frame || !data || !data_size || !next_offset ||
        (mtu != 8u && mtu != 64u)) {
        return UFF_ERR_ARGUMENT;
    }
    if (length < 16u || length > UFF_WIRE_FRAME_MAX || offset >= length) {
        return UFF_ERR_RANGE;
    }
    size_t n = length - offset;
    if (n > mtu - 4u) {
        n = mtu - 4u;
    }
    size_t out_len = dlc_bytes(4u + n);
    memset(data, 0, out_len);
    data[0] = tag;
    data[1] = (uint8_t)n;
    if (offset + n == length) {
        data[1] |= 0x80u;
    }
    write16(data + 2, (uint16_t)offset);
    memcpy(data + 4, frame + offset, n);
    *data_size = out_len;
    *next_offset = offset + n;
    return UFF_OK;
}

uff_status_t uff_can_feed(uff_can_rx_t* rx, const uint8_t* data, size_t length,
                          uff_frame_t* frame, bool* complete) {
    if (!rx || !data || !frame || !complete) {
        return UFF_ERR_ARGUMENT;
    }
    *complete = false;
    if (length < 5u || length > 64u || dlc_bytes(length) != length) {
        rx->active = false;
        return UFF_ERR_FORMAT;
    }
    size_t n = data[1] & 0x3fu;
    size_t offset = read16(data + 2);
    bool last = (data[1] & 0x80u) != 0;
    if (!n || (data[1] & 0x40u) || dlc_bytes(4u + n) != length ||
        offset > UFF_WIRE_FRAME_MAX || n > UFF_WIRE_FRAME_MAX - offset) {
        rx->active = false;
        return UFF_ERR_FORMAT;
    }
    for (size_t i = 4u + n; i < length; i++) {
        if (data[i]) {
            rx->active = false;
            return UFF_ERR_FORMAT;
        }
    }
    if (offset == 0) {
        rx->used = 0;
        rx->tag = data[0];
        rx->active = true;
    }
    if (!rx->active || rx->tag != data[0] || rx->used != offset) {
        rx->active = false;
        return UFF_ERR_CONFLICT;
    }
    memcpy(rx->bytes + offset, data + 4, n);
    rx->used += n;
    if (!last) {
        return UFF_OK;
    }
    rx->active = false;
    uff_status_t status = uff_frame_decode(rx->bytes, rx->used, frame);
    *complete = status == UFF_OK;
    return status;
}
