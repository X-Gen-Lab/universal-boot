/**
 * \file            stm32_flash.c
 * \brief           Operate the F103RB and F407VG flash controllers.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "stm32_port.h"

#define REG32(a) (*(volatile uint32_t*)(uintptr_t)(a))
#ifdef UFF_STAGE0_BUILD
#define RAMFUNC __attribute__((section(".rootpulse"), noinline))
#else
#define RAMFUNC __attribute__((section(".ramfunc"), noinline))
#endif
#if UFF_BOARD_F1
#define FLASH_BASE_REG 0x40022000u
#define FLASH_CR REG32(FLASH_BASE_REG + 0x10u)
#define FLASH_SR REG32(FLASH_BASE_REG + 0x0cu)
#define FLASH_AR REG32(FLASH_BASE_REG + 0x14u)
#define FLASH_BUSY 1u
#define FLASH_ERRORS ((1u << 2) | (1u << 4))
#define FLASH_EOP (1u << 5)
#define FLASH_LOCK (1u << 7)
#define FLASH_START (1u << 6)
#else
#define FLASH_BASE_REG 0x40023c00u
#define FLASH_CR REG32(FLASH_BASE_REG + 0x10u)
#define FLASH_SR REG32(FLASH_BASE_REG + 0x0cu)
#define FLASH_BUSY (1u << 16)
#define FLASH_ERRORS 0xf2u
#define FLASH_EOP 1u
#define FLASH_LOCK (1u << 31)
#define FLASH_START (1u << 16)
#endif
#define FLASH_KEY REG32(FLASH_BASE_REG + 4u)
#define FLASH_PROGRAM 1u
#define FLASH_ERASE 2u

typedef struct {
    uint16_t count;
    uint32_t size;
} sector_run_t;

static const sector_run_t s_runs[] = {UFF_BOARD_SECTOR_RUNS};

static bool fits(uint64_t offset, uint64_t length) {
    return offset <= UFF_BOARD_FLASH_SIZE &&
           length <= UFF_BOARD_FLASH_SIZE - offset;
}

static uff_status_t locate(uint64_t offset, uff_sector_t* sector,
                           uint32_t* number) {
    if (!sector || !number || offset >= UFF_BOARD_FLASH_SIZE) {
        return UFF_ERR_RANGE;
    }
    uint32_t base = 0, ordinal = 0;
    for (size_t i = 0; i < sizeof(s_runs) / sizeof(s_runs[0]); ++i) {
        uint32_t length = s_runs[i].size * s_runs[i].count;
        if (offset < base + length) {
            uint32_t index = ((uint32_t)offset - base) / s_runs[i].size;
            *number = ordinal + index;
            sector->offset = base + index * s_runs[i].size;
            sector->size = s_runs[i].size;
            return UFF_OK;
        }
        base += length;
        ordinal += s_runs[i].count;
    }
    return UFF_ERR_LAYOUT;
}

static uff_status_t sector_at(void* context, uint64_t offset,
                              uff_sector_t* sector) {
    (void)context;
    uint32_t index;
    return locate(offset, sector, &index);
}

static uff_status_t read_bytes(void* context, uint64_t offset, void* data,
                               size_t length) {
    (void)context;
    if ((!data && length) || !fits(offset, length)) {
        return UFF_ERR_RANGE;
    }
    const volatile uint8_t* from =
        (const volatile uint8_t*)(uintptr_t)(UFF_BOARD_FLASH_BASE + offset);
    for (size_t i = 0; i < length; ++i) {
        ((uint8_t*)data)[i] = from[i];
    }
    return UFF_OK;
}

/* The pulse and busy polling execute from initialized SRAM, without a Flash
 * literal fetch or ISR. A stuck pulse expires the independently running IWDG.
 * A single owner enters from privileged Thread mode with HSI active. */
static RAMFUNC uff_status_t pulse(uint32_t address, uint32_t sector,
                                  uint16_t value, bool erase) {
    uint32_t mask;
    __asm__ volatile("mrs %0, primask\ncpsid i" : "=r"(mask)::"memory");
    uff_status_t status = UFF_ERR_IO;
    if (!(FLASH_SR & FLASH_BUSY)) {
        if (FLASH_CR & FLASH_LOCK) {
            FLASH_KEY = 0x45670123u;
            FLASH_KEY = 0xcdef89abu;
        }
        if (!(FLASH_CR & FLASH_LOCK)) {
            FLASH_SR = FLASH_ERRORS | FLASH_EOP;
            if (erase) {
#if UFF_BOARD_F1
                (void)sector;
                FLASH_CR = FLASH_ERASE;
                FLASH_AR = address;
                FLASH_CR = FLASH_ERASE | FLASH_START;
#else
                /* PSIZE x8 is valid across the non-VPP supply range. */
                uint32_t mode = FLASH_ERASE | (sector << 3);
                FLASH_CR = mode;
                FLASH_CR = mode | FLASH_START;
#endif
            } else {
                FLASH_CR = FLASH_PROGRAM;
#if UFF_BOARD_F1
                *(volatile uint16_t*)(uintptr_t)address = value;
#else
                *(volatile uint8_t*)(uintptr_t)address = (uint8_t)value;
#endif
            }
            __asm__ volatile("dsb" ::: "memory");
            while (FLASH_SR & FLASH_BUSY) {
                __asm__ volatile("nop");
            }
            uint32_t finished = FLASH_SR;
            /* F407 sets EOP only with IRQ delivery enabled. In polling
             * mode use completion, individual error bits and array readback. */
#if UFF_BOARD_F1
            if (!(finished & FLASH_ERRORS) && (finished & FLASH_EOP)) {
#else
            if (!(finished & FLASH_ERRORS)) {
#endif
                status = UFF_OK;
            }
            FLASH_CR = FLASH_LOCK;
            FLASH_SR = FLASH_ERRORS | FLASH_EOP;
            __asm__ volatile("dsb\nisb" ::: "memory");
        }
    }
    __asm__ volatile("msr primask, %0" ::"r"(mask) : "memory");
    return status;
}

static uff_status_t program(void* context, uint64_t offset, const void* data,
                            size_t length) {
    (void)context;
    if ((!data && length) || !fits(offset, length)) {
        return UFF_ERR_RANGE;
    }
    if (!uff_stm32_write_allowed(offset, length, false)) {
        return UFF_ERR_ACCESS;
    }
    if (offset % UFF_BOARD_PROGRAM_UNIT || length % UFF_BOARD_PROGRAM_UNIT) {
        return UFF_ERR_ALIGNMENT;
    }
    const uint8_t* input = data;
    for (size_t i = 0; i < length; i += UFF_BOARD_PROGRAM_UNIT) {
        uint32_t address = UFF_BOARD_FLASH_BASE + (uint32_t)offset + i;
#if UFF_BOARD_F1
        uint16_t value = input[i] | (uint16_t)((uint16_t)input[i + 1] << 8);
        volatile const uint16_t* cell = (volatile const uint16_t*)address;
        const uint16_t erased = UINT16_MAX;
#else
        uint16_t value = input[i];
        volatile const uint8_t* cell = (volatile const uint8_t*)address;
        const uint16_t erased = UINT8_MAX;
#endif
        if (*cell == value) {
            continue;
        }
        if (*cell != erased) {
            return UFF_ERR_PROGRAM;
        }
        uff_stm32_watchdog_feed();
        uff_status_t result = pulse(address, 0, value, false);
        if (result != UFF_OK || *cell != value) {
            return UFF_ERR_IO;
        }
    }
    return UFF_OK;
}

static uff_status_t erase_range(void* context, uint64_t offset,
                                uint64_t length) {
    (void)context;
    if (!fits(offset, length)) {
        return UFF_ERR_RANGE;
    }
    if (!uff_stm32_write_allowed(offset, length, true)) {
        return UFF_ERR_ACCESS;
    }
    uint64_t end = offset + length;
    /* Validate the final boundary before issuing even the first sector pulse.
     */
    if (length) {
        uff_sector_t last;
        uint32_t index;
        if (locate(end - 1u, &last, &index) != UFF_OK ||
            last.offset + last.size != end) {
            return UFF_ERR_ALIGNMENT;
        }
    }
    while (offset < end) {
        uff_sector_t sector;
        uint32_t index;
        if (locate(offset, &sector, &index) != UFF_OK ||
            offset != sector.offset) {
            return UFF_ERR_ALIGNMENT;
        }
        uff_stm32_watchdog_feed();
        uff_status_t result =
            pulse(UFF_BOARD_FLASH_BASE + (uint32_t)offset, index, 0, true);
        if (result != UFF_OK) {
            return result;
        }
        const volatile uint8_t* contents =
            (const volatile uint8_t*)(uintptr_t)(UFF_BOARD_FLASH_BASE + offset);
        for (size_t i = 0; i < sector.size; ++i) {
            if (contents[i] != UINT8_MAX) {
                return UFF_ERR_IO;
            }
        }
        offset += sector.size;
    }
    return UFF_OK;
}

static uff_status_t sync_device(void* context) {
    (void)context;
    __asm__ volatile("dsb" ::: "memory");
    return (FLASH_SR & (FLASH_BUSY | FLASH_ERRORS)) ? UFF_ERR_IO : UFF_OK;
}

const uff_storage_ops_t uff_stm32_flash_ops = {read_bytes, program, erase_range,
                                               sync_device, sector_at};
