/**
 * \file            cortex_m.h
 * \brief           Cortex-M3/M4 reset-context application handoff.
 * \author          X-Gen-Lab
 */
#ifndef UFF_CORTEX_M_H
#define UFF_CORTEX_M_H

#include "uff/types.h"
#include <stddef.h>
#include <stdint.h>

/** Caller supplies an authenticated, stable, mapped vector interval. */
uff_status_t uff_cortex_m_validate_entry(uint32_t vectors, uint32_t image_end,
                                         uint32_t sram_base, uint32_t sram_size,
                                         uint32_t alignment);
/** Read a bounded payload-relative range from mapped or staging storage. */
typedef uff_status_t (*uff_vector_read_t)(const void* context, uint32_t offset,
                                          uint8_t* bytes, size_t size);
/** Validate MSP and the first instruction of Reset, NMI and HardFault. */
uff_status_t uff_cortex_m_inspect(uint32_t vectors, uint32_t end,
                                  uint32_t ram_base, uint32_t ram_size,
                                  uint32_t alignment, uff_vector_read_t read,
                                  const void* context);
/** Quiesce boot-owned IRQ state. Caller drains all peripherals before entry. */
_Noreturn void uff_cortex_m_jump(uint32_t vectors);
_Noreturn void uff_cortex_m_reset(void);
#endif
