/**
 * \file            cortex_m.c
 * \brief           Validate a signed payload's stack and Thumb reset vector.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "cortex_m.h"
#include <stdbool.h>

#define REG32(a) (*(volatile uint32_t*)(uintptr_t)(a))

static uint32_t le32(const uint8_t* bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

uff_status_t uff_cortex_m_inspect(uint32_t vectors, uint32_t end,
                                  uint32_t ram_base, uint32_t ram_size,
                                  uint32_t alignment, uff_vector_read_t read,
                                  const void* context) {
    if (!read || alignment < 128u || (alignment & (alignment - 1u)) ||
        (vectors & (alignment - 1u)) || end < vectors || end - vectors < 16u) {
        return UFF_ERR_FORMAT;
    }
    uint8_t words[16];
    uff_status_t r = read(context, 0, words, sizeof(words));
    if (r != UFF_OK) {
        return r;
    }
    uint32_t stack = le32(words);
    if ((stack & 7u) || stack <= ram_base || stack - ram_base > ram_size) {
        return UFF_ERR_FORMAT;
    }
    for (size_t i = 1; i < 4; ++i) {
        uint32_t handler = le32(words + i * 4u);
        uint32_t code = handler & ~1u;
        if (!(handler & 1u) || code < vectors + 16u || code >= end ||
            end - code < 2u) {
            return UFF_ERR_FORMAT;
        }
        uint8_t first[2];
        r = read(context, code - vectors, first, sizeof(first));
        if (r != UFF_OK) {
            return r;
        }
        /* Thumb-2 encodes a 32-bit instruction with prefix 11101/11110/11111.
         */
        if ((first[1] & 0xf8u) >= 0xe8u && end - code < 4u) {
            return UFF_ERR_FORMAT;
        }
    }
    return UFF_OK;
}

static uff_status_t mapped_read(const void* context, uint32_t offset,
                                uint8_t* output, size_t size) {
    uintptr_t vectors = (uintptr_t)context;
    for (size_t i = 0; i < size; ++i) {
        output[i] = *(const volatile uint8_t*)(vectors + offset + i);
    }
    return UFF_OK;
}

uff_status_t uff_cortex_m_validate_entry(uint32_t vectors, uint32_t image_end,
                                         uint32_t sram_base, uint32_t sram_size,
                                         uint32_t alignment) {
    return uff_cortex_m_inspect(vectors, image_end, sram_base, sram_size,
                                alignment, mapped_read,
                                (const void*)(uintptr_t)vectors);
}

extern _Noreturn void uff_cortex_m_transfer(uint32_t vectors);

_Noreturn void uff_cortex_m_jump(uint32_t vectors) {
    __asm__ volatile("cpsid i" ::: "memory");
    REG32(0xe000e010u) = 0;                       /* SysTick CTRL */
    REG32(0xe000ed04u) = (1u << 27) | (1u << 25); /* PendSV/SysTick */
    unsigned banks = (REG32(0xe000e004u) & 15u) + 1u;
    for (unsigned i = 0; i < banks; ++i) {
        REG32(0xe000e180u + 4u * i) = UINT32_MAX; /* NVIC ICER */
        REG32(0xe000e280u + 4u * i) = UINT32_MAX; /* NVIC ICPR */
    }
    REG32(0xe000ed08u) = vectors; /* VTOR */
    __asm__ volatile("dsb\nisb" ::: "memory");
    uff_cortex_m_transfer(vectors);
}

_Noreturn void uff_cortex_m_reset(void) {
    __asm__ volatile("dsb" ::: "memory");
    REG32(0xe000ed0cu) = (0x5fau << 16) | (REG32(0xe000ed0cu) & 0x700u) | 4u;
    __asm__ volatile("dsb" ::: "memory");
    for (;;) {
        __asm__ volatile("wfi");
    }
}
