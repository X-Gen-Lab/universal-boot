/**
 * \file            boot_main.c
 * \brief           Select a verified APP or serve UART maintenance.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "cortex_m.h"
#include "reference.h"
#include "stm32_port.h"
#include "uff/protocol.h"

static uff_engine_t s_engine;
static uff_service_t s_service;
static uff_stream_t s_stream;
static uint8_t s_reply[UFF_SERVICE_REPLY_MAX];
__attribute__((
    section(".uff_mailbox"))) static volatile uff_mailbox_t s_mailbox;

static bool authorize(void* context, uff_command_t command, uint64_t tx) {
    (void)command;
    (void)tx;
    return *(const bool*)context;
}

static uff_status_t handoff(const uff_boot_target_t* boot) {
    if (boot->slot != UFF_SLOT_PRIMARY && boot->slot != UFF_SLOT_SECONDARY) {
        return UFF_ERR_LAYOUT;
    }
    const uff_partition_t* slot = s_engine.slots[boot->slot];
    if (!slot || boot->image.envelope_size != UFF_BOARD_ENVELOPE ||
        boot->image.payload_size > slot->size - UFF_BOARD_ENVELOPE) {
        return UFF_ERR_RANGE;
    }
    uint32_t vectors = UFF_BOARD_FLASH_BASE + (uint32_t)slot->offset +
                       boot->image.envelope_size;
    uint32_t end = vectors + boot->image.payload_size;
    if (boot->image.link_address != vectors ||
        uff_cortex_m_validate_entry(vectors, end, UFF_BOARD_RAM_BASE,
                                    UFF_BOARD_STACK_RAM_SIZE,
                                    UFF_BOARD_ALIGNMENT) != UFF_OK) {
        return UFF_ERR_FORMAT;
    }
    s_mailbox.target = *boot;
    s_mailbox.magic = UFF_MAIL_MAGIC;
    uff_stm32_watchdog_feed();
    uff_cortex_m_jump(vectors);
}

void uff_firmware_main(void) {
    if (uff_stm32_open() != UFF_OK || uff_stm32_watchdog_start() != UFF_OK) {
        return;
    }
    s_mailbox.magic = 0;
    bool admitted = uff_stm32_maintenance();
    if (uff_engine_open(&s_engine, &uff_board_engine) != UFF_OK) {
        /* An ambiguous/corrupt journal needs supervised factory repair. */
        return;
    }
#if UFF_BOARD_TWO_STAGE
    extern const uint8_t uff_vectors[];
    uint8_t bank =
        (uintptr_t)uff_vectors == UFF_BOARD_STAGE1A_ADDR + UFF_BOARD_ENVELOPE
            ? 0u
            : 1u;
    const uff_root_gate_t* gate =
        (const uff_root_gate_t*)(UFF_BOARD_FLASH_BASE + 0x240u);
    if (gate->abi != UFF_ROOT_ABI || gate->confirm(bank) != UFF_OK) {
        return;
    }
#endif
    if (uff_reference_maintenance(&s_engine, &admitted) != UFF_OK) {
        /* IWDG resets and reopens the last durable request. */
        return;
    }
    if (admitted && !s_engine.status.has_confirmed &&
        s_engine.status.transaction_id == 0) {
        /* A blank APP remains in rescue. Enrollment itself re-verifies
         * factory authorization, untouched journal and the preloaded image. */
        (void)uff_boot_enroll_factory(&s_engine, 1u);
        if (uff_engine_open(&s_engine, &uff_board_engine) != UFF_OK) {
            return;
        }
    }
    if (!admitted) {
        uff_boot_target_t target;
        for (;;) {
            uff_stm32_watchdog_feed();
            uff_status_t selected = uff_boot_select(&s_engine, &target);
            if (selected == UFF_OK) {
                (void)handoff(&target);
                if (!target.trial) {
                    break;
                }
                /* A changing medium can still fail between the preflight and
                 * final vector read. Preserve the persisted trial debit. */
                uff_status_t rollback = uff_boot_request_rollback(&s_engine);
                if (rollback != UFF_OK && rollback != UFF_ERR_UNSUPPORTED &&
                    rollback != UFF_ERR_STATE) {
                    break;
                }
                continue;
            }
            if (selected != UFF_ERR_AGAIN) {
                break;
            }
            uff_status_t step = uff_engine_step(&s_engine);
            if (step != UFF_OK && step != UFF_ERR_AGAIN) {
                break;
            }
        }
    }
    uff_stm32_uart_open();
    if (uff_service_init(&s_service, &s_engine, authorize, &admitted) !=
        UFF_OK) {
        return;
    }
    unsigned idle_ticks = 0;
    for (;;) {
        uff_stm32_watchdog_feed();
        if (uff_stm32_tick() && idle_ticks < 10u && ++idle_ticks == 10u) {
            uff_stream_reset(&s_stream);
        }
        if (s_engine.status.phase == UFF_PHASE_INSTALLING ||
            s_engine.status.phase == UFF_PHASE_REVERTING ||
            s_engine.status.phase == UFF_PHASE_CONFIRMING) {
            uff_status_t result = uff_engine_step(&s_engine);
            if (result != UFF_OK && result != UFF_ERR_AGAIN) {
                return;
            }
        }
        uint8_t byte;
        if (!uff_stm32_uart_receive(&byte)) {
            continue;
        }
        idle_ticks = 0;
        uff_frame_t frame;
        bool complete = false;
        if (uff_stream_feed(&s_stream, byte, &frame, &complete) != UFF_OK ||
            !complete) {
            continue;
        }
        size_t size;
        bool reset = false;
        if (uff_service_dispatch(&s_service, &frame, s_reply, sizeof(s_reply),
                                 &size, &reset) == UFF_OK &&
            uff_stm32_uart_send(s_reply, size) == UFF_OK && reset) {
            uff_stm32_uart_close();
            uff_cortex_m_reset();
        }
    }
}
