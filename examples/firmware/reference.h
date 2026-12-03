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

#ifdef __cplusplus
extern "C" {
#endif

/** Consume a resumable local request and offer B1 control for one boot. */
uff_status_t uff_reference_maintenance(uff_engine_t* engine, bool* admitted);
/** Check the board's actual handoff and let the trial APP confirm locally. */
uff_status_t uff_reference_start_app(uff_engine_t* engine,
                                     const uff_engine_config_t* config,
                                     const volatile uff_mailbox_t* mailbox,
                                     uintptr_t vectors,
                                     uintptr_t active_vectors);
/** Product-defined bounded startup checks, run by the trial APP. */
bool uff_product_self_test(void);

#ifdef __cplusplus
}
#endif
#endif
