/**
 * \file            stm32_image.c
 * \brief           Verify staged Cortex-M entry vectors.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "cortex_m.h"
#include "stm32_port.h"

typedef struct {
    const uff_partition_t* partition;
    uint32_t envelope_size;
} payload_t;

static uff_status_t read_payload(const void* context, uint32_t offset,
                                 uint8_t* output, size_t size) {
    const payload_t* source = context;
    return uff_partition_read(source->partition,
                              (uint64_t)source->envelope_size + offset, output,
                              size);
}

uff_status_t uff_stm32_validate_image(void* context,
                                      const uff_partition_t* source,
                                      const uff_image_t* verified) {
    (void)context;
    if (!verified || !source) {
        return UFF_ERR_ARGUMENT;
    }
    if (verified->envelope_size != UFF_BOARD_ENVELOPE ||
        verified->payload_size < 8u || verified->link_address > UINT32_MAX ||
        verified->payload_size > UINT32_MAX - verified->link_address) {
        return UFF_ERR_FORMAT;
    }
    uint32_t vectors = (uint32_t)verified->link_address;
    payload_t payload = {source, verified->envelope_size};
    return uff_cortex_m_inspect(vectors, vectors + verified->payload_size,
                                UFF_BOARD_RAM_BASE, UFF_BOARD_STACK_RAM_SIZE,
                                UFF_BOARD_ALIGNMENT, read_payload, &payload);
}
