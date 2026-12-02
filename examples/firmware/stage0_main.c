/**
 * \file            stage0_main.c
 * \brief           F407 two-bank software root and physical service gate.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "cortex_m.h"
#include "reference.h"
#include "stm32_port.h"
#include "uff/stage0.h"

#define ROOT_PART(name, rights)                                                \
    {&uff_board_flash, UFF_BOARD_##name##_ADDR - UFF_BOARD_FLASH_BASE,         \
     UFF_BOARD_##name##_SIZE, (rights)}
static const uff_partition_t s_root_state[2] = {
    ROOT_PART(ROOT_STATE0, UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE),
    ROOT_PART(ROOT_STATE1, UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE)};
static const uff_partition_t s_floor =
    ROOT_PART(ROOT_FLOOR, UFF_PARTITION_WRITABLE);
static const uff_partition_t s_banks[2] = {
    ROOT_PART(STAGE1A, UFF_PARTITION_WRITABLE),
    ROOT_PART(STAGE1B, UFF_PARTITION_WRITABLE)};

typedef struct {
    uintptr_t caller;
    bool admitted;
    bool root_boot;
} root_context_t;

static uff_status_t read_floor(void* context, uint32_t* value) {
    (void)context;
    /* Erase is never exposed. A partially programmed frontier byte counts as
     * consumed; holes are a corruption error. Raw SWD access can replay this
     * software floor, so it cannot stand in for an OTP root. */
    const volatile uint8_t* bytes =
        (const volatile uint8_t*)UFF_BOARD_ROOT_FLOOR_ADDR;
    uint32_t used = 0;
    while (used < UFF_BOARD_ROOT_FLOOR_SIZE && bytes[used] != UINT8_MAX) {
        ++used;
    }
    for (uint32_t i = used; i < UFF_BOARD_ROOT_FLOOR_SIZE; ++i) {
        if (bytes[i] != UINT8_MAX) {
            return UFF_ERR_FORMAT;
        }
    }
    *value = used;
    return UFF_OK;
}

static uff_status_t advance_floor(void* context, uint32_t target) {
    uint32_t used;
    uff_status_t status = read_floor(context, &used);
    if (status != UFF_OK || target > s_floor.size || target < used) {
        return status == UFF_OK ? UFF_ERR_RANGE : status;
    }
    const uint8_t consumed = 0;
    while (used < target) {
        status = uff_partition_program(&s_floor, used, &consumed, 1);
        if (status != UFF_OK) {
            return status;
        }
        ++used;
    }
    return uff_partition_sync(&s_floor);
}

static uff_status_t caller(void* context, uint8_t bank) {
    if (!context || bank > 1u) {
        return UFF_ERR_ACCESS;
    }
    uint32_t base = UFF_BOARD_FLASH_BASE + (uint32_t)s_banks[bank].offset;
    uint32_t start = base + UFF_BOARD_ENVELOPE;
    const root_context_t* gate = context;
    return gate->caller >= start && gate->caller < base + s_banks[bank].size &&
                   *(volatile const uint32_t*)0xe000ed08u == start
               ? UFF_OK
               : UFF_ERR_ACCESS;
}

static uff_status_t can_install(void* context, uint8_t target) {
    const root_context_t* gate = context;
    if (target > 1u || !gate || !gate->admitted) {
        return UFF_ERR_ACCESS;
    }
    return gate->root_boot ? UFF_OK : caller(context, (uint8_t)(1u - target));
}

static uff_status_t check_vectors(void* context, uint64_t entry, uint64_t end) {
    (void)context;
    if (end > UINT32_MAX || entry > end) {
        return UFF_ERR_RANGE;
    }
    return uff_cortex_m_validate_entry(
        (uint32_t)entry, (uint32_t)end, UFF_BOARD_RAM_BASE,
        UFF_BOARD_STACK_RAM_SIZE, UFF_BOARD_ALIGNMENT);
}

static void branch(void* context, uint64_t entry) {
    (void)context;
    uff_stm32_watchdog_feed();
    uff_cortex_m_jump((uint32_t)entry);
}

static const uff_stage0_ops_t s_ops = {
    read_floor, advance_floor, caller, check_vectors, branch, can_install};

static uff_stage0_t root(root_context_t* context) {
    uff_stage0_t config = {
        .bank = {{&s_banks[0], UFF_BOARD_STAGE1A_ADDR,
                  UFF_BOARD_STAGE1A_ADDR + UFF_BOARD_ENVELOPE},
                 {&s_banks[1], UFF_BOARD_STAGE1B_ADDR,
                  UFF_BOARD_STAGE1B_ADDR + UFF_BOARD_ENVELOPE}},
        .image_policy = uff_board_engine.policy,
        .control = {{&s_root_state[0], &s_root_state[1]}},
        .trials = (uint8_t)uff_board_engine.max_attempts,
        .ops = &s_ops,
        .context = context,
        .max_security_counter = UFF_BOARD_ROOT_FLOOR_SIZE};
    config.image_policy.kind = UFF_IMAGE_STAGE1;
    config.image_policy.keys = &uff_board_root_key;
    config.image_policy.key_count = 1;
    return config;
}

static uff_status_t confirm_gate(uint8_t bank) {
    root_context_t context = {(uintptr_t)__builtin_return_address(0), false,
                              false};
    uff_stage0_t config = root(&context);
    return uff_stage0_confirm(&config, bank);
}

static uff_status_t offer_gate(uint8_t bank) {
    root_context_t context = {(uintptr_t)__builtin_return_address(0),
                              uff_stm32_maintenance(), false};
    uff_stage0_t config = root(&context);
    if (can_install(&context, bank) != UFF_OK) {
        return UFF_ERR_ACCESS;
    }
    return uff_stage0_offer(&config, bank);
}

static uff_status_t install_gate(void) {
    root_context_t context = {(uintptr_t)__builtin_return_address(0),
                              uff_stm32_maintenance(), false};
    uff_stage0_t config = root(&context);
    /* Staging is a fixed independent range supplied by the service fixture. */
    return uff_stage0_install(&config, &uff_board_stage1_staging);
}

__attribute__((section(".uff_root_api"), used))
const uff_root_gate_t uff_root_api = {UFF_ROOT_ABI, confirm_gate, offer_gate,
                                      install_gate};

void uff_firmware_main(void) {
    if (uff_stm32_open() != UFF_OK || uff_stm32_watchdog_start() != UFF_OK) {
        return;
    }
    root_context_t context = {0, uff_stm32_maintenance(), true};
    uff_stage0_t config = root(&context);
    if (context.admitted) {
        (void)uff_stage0_provision(&config, 0);
        /* Recovery can retry a signed, independently staged repair before
         * either Stage 1 bank executes. Empty staging is harmless. */
        (void)uff_stage0_install(&config, &uff_board_stage1_staging);
    }
    (void)uff_stage0_boot(&config);
    /* On root verification failure, manufacturer ROM/SWD recovery is physical.
     */
}
