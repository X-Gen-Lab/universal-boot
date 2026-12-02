/**
 * \file            stage0.h
 * \brief           Authenticated two-bank Stage 1 selection by protected code.
 * \author          X-Gen-Lab
 */
#ifndef UFF_STAGE0_H
#define UFF_STAGE0_H

#include "uff/image.h"
#include "uff/state.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Exact, executable bank. entry is the signed payload/vector address. */
typedef struct {
    const uff_partition_t* slot;
    uint64_t mapped_base;
    uint64_t entry;
} uff_stage0_bank_t;

/**
 * \brief           Product trust boundary, called synchronously under one
 * owner. \details         advance_floor must durably set max(current,value).
 *                  confirm_caller authenticates the currently executing bank
 *                  through a protected call gate. validate_entry checks
 *                  architecture-specific vectors against [entry,end).
 *                  handoff quiesces hardware and transfers control.
 */
typedef struct {
    uff_status_t (*read_floor)(void* context, uint32_t* value);
    uff_status_t (*advance_floor)(void* context, uint32_t value);
    uff_status_t (*confirm_caller)(void* context, uint8_t bank);
    uff_status_t (*validate_entry)(void* context, uint64_t entry, uint64_t end);
    void (*handoff)(void* context, uint64_t entry);
    /** Privileged gate ensures the destination is currently quiescent. */
    uff_status_t (*authorize_install)(void* context, uint8_t bank);
} uff_stage0_ops_t;

/** Stage 0, its key policy, control pages and counter require protection. */
typedef struct {
    uff_stage0_bank_t bank[2];
    uff_image_policy_t image_policy;
    uff_state_t control;
    uint8_t trials;
    const uff_stage0_ops_t* ops;
    void* context;
    /** Largest representable value of the protected counter on this board. */
    uint32_t max_security_counter;
} uff_stage0_t;

/** Factory-only enrollment on a completely erased journal, after verification.
 */
uff_status_t uff_stage0_provision(const uff_stage0_t* config, uint8_t bank);

/**
 * \brief           Install a signed Stage 1 into the inactive executable bank.
 * \details         Stage 1 or recovery may call this while running confirmed
 *                  code. The staging partition must be disjoint and immutable
 *                  during the call. One owner serializes all root operations.
 *                  An interrupted copy can be retried from the preserved
 * source.
 */
uff_status_t uff_stage0_install(const uff_stage0_t* config,
                                const uff_partition_t* staging);

/** Mark an independently preloaded, authenticated, inactive bank for trial. */
uff_status_t uff_stage0_offer(const uff_stage0_t* config, uint8_t bank);

/**
 * \brief           Verify the selected bank on reset and transfer control.
 * \details         Trial attempts are durably consumed before handoff. A
 *                  returning handoff is a failure. Any error returns to the
 *                  protected recovery caller without executing another image.
 */
uff_status_t uff_stage0_boot(const uff_stage0_t* config);

/**
 * \brief           Confirm the current Stage 1 after its protected self-test.
 * \details         An interrupted counter advance is resumed before next boot.
 *                  Only the authenticated currently running bank may confirm.
 */
uff_status_t uff_stage0_confirm(const uff_stage0_t* config, uint8_t bank);

#ifdef __cplusplus
}
#endif
#endif
