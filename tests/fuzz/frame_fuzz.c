/**
 * \file            frame_fuzz.c
 * \brief           Exercise bounded stream, frame and CAN decoding contracts.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/protocol.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* bytes, size_t length) {
    uff_stream_t stream = {0};
    uff_can_rx_t can = {0};
    uff_frame_t frame;
    bool complete;
    if (length > UFF_WIRE_FRAME_MAX + 64) {
        return 0;
    }
    if (uff_frame_decode(bytes, length, &frame) == UFF_OK) {
        uint8_t encoded[UFF_WIRE_FRAME_MAX];
        size_t written;
        if (uff_frame_encode(&frame, encoded, sizeof(encoded), &written) !=
                UFF_OK ||
            written != length || memcmp(encoded, bytes, written) != 0) {
            abort();
        }
    }
    for (size_t i = 0; i < length; ++i) {
        (void)uff_stream_feed(&stream, bytes[i], &frame, &complete);
    }
    size_t offset = 0;
    while (offset < length) {
        size_t count = 1u + (bytes[offset++] % 64u);
        if (count > length - offset) {
            count = length - offset;
        }
        (void)uff_can_feed(&can, bytes + offset, count, &frame, &complete);
        offset += count;
    }
    return 0;
}
