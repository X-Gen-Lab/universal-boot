/**
 * \file            state.h
 * \brief           Two-region crash-recoverable journal for opaque snapshots.
 * \author          X-Gen-Lab
 */
#ifndef UFF_STATE_H
#define UFF_STATE_H

#include "uff/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UFF_STATE_MAX_PAYLOAD 512U
#define UFF_STATE_MAX_PROGRAM_UNIT 256U

/** Two independent whole erase regions, each marked WRITABLE and STATE. */
typedef struct {
    const uff_partition_t* pages[2];
} uff_state_t;

/** Check geometry, rights, disjointness and capacity of both journal regions.
 */
uff_status_t uff_state_validate(const uff_state_t* state);

/**
 * \brief           Load the newest committed and CRC-checked snapshot.
 * \details         Both output scalars are required. On CAPACITY they report
 *                  the required length and its generation. An entirely erased
 *                  journal returns NOT_FOUND. Unreadable media returns its
 *                  storage error. Dirty media without a valid snapshot returns
 *                  FORMAT and requires authorized recovery. With valid
 *                  arguments, other failures leave both scalars zero.
 *                  Only OK publishes usable payload bytes. An inconsistent
 *                  final read returns IO. No allocation.
 */
uff_status_t uff_state_load(const uff_state_t* state, void* data,
                            size_t capacity, size_t* length,
                            uint64_t* sequence);

/**
 * \brief           Durably append or rotate one snapshot, up to 512 bytes.
 * \details         The caller owns serialization across load/store. A rotation
 *                  preserves the preceding committed snapshot until the new
 *                  body has been verified and its separate marker committed.
 *                  After an I/O error reload before making further decisions.
 *                  An identical snapshot is idempotent. By default each new
 *                  snapshot freshly erases the alternate area, including on
 *                  media with invisible ECC programming state. Only verified
 *                  STATE_APPEND_SAFE media may append to erased-looking slots.
 */
uff_status_t uff_state_store(const uff_state_t* state, const void* data,
                             size_t length);

#ifdef __cplusplus
}
#endif
#endif
