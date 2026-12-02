/**
 * \file            reference.h
 * \brief           Fixed handoff mailbox and optional Stage 0 call gate.
 * \author          X-Gen-Lab
 */
#ifndef UFF_REFERENCE_H
#define UFF_REFERENCE_H
#include "uff/boot.h"

typedef struct {
    uint32_t magic;
    uff_boot_target_t target;
} uff_mailbox_t;
#define UFF_MAIL_MAGIC 0x55464d31u
#define UFF_ROOT_ABI 0x55465231u
/** Located at the fixed, read-only root table address 0x08000240. */
typedef struct {
    uint32_t abi;
    uff_status_t (*confirm)(uint8_t bank);
    uff_status_t (*offer)(uint8_t bank);
    uff_status_t (*install_from_staging)(void);
} uff_root_gate_t;
#endif
