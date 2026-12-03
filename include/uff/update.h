/**
 * \file            update.h
 * \brief           Durable single-component update transactions.
 * \author          X-Gen-Lab
 */
#ifndef UFF_UPDATE_H
#define UFF_UPDATE_H

#include "uff/image.h"
#include "uff/state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UFF_UPDATE_BUFFER_SIZE 256U

typedef enum {
    UFF_INSTALL_DIRECT = 0,
    UFF_INSTALL_COPY,
    UFF_INSTALL_SWAP,
    UFF_INSTALL_XIP
} uff_strategy_t;

typedef enum {
    UFF_PHASE_IDLE = 0,
    UFF_PHASE_DOWNLOADING,
    UFF_PHASE_READY,
    UFF_PHASE_INSTALLING,
    UFF_PHASE_TRIAL,
    UFF_PHASE_REVERTING,
    UFF_PHASE_CONFIRMING,
    UFF_PHASE_RECOVERY
} uff_phase_t;

typedef enum {
    UFF_RESULT_NONE = 0,
    UFF_RESULT_CONFIRMED,
    UFF_RESULT_ABORTED,
    UFF_RESULT_ROLLED_BACK,
    UFF_RESULT_FAILED
} uff_result_t;

/** Optional protected monotonic counter. advance is idempotent for equality. */
typedef struct {
    uff_status_t (*read)(void* context, uint32_t* value);
    uff_status_t (*advance)(void* context, uint32_t value);
    void* context;
    bool bounded;
    uint32_t maximum; /**< Inclusive hardware limit when bounded is true. */
} uff_floor_t;

/** Immutable for the lifetime of an engine. Map contains both state pages. */
typedef struct {
    const uff_layout_t* layout;
    uff_state_t state;
    uff_image_policy_t policy;
    uff_strategy_t strategy;
    uint32_t max_attempts;
    uint64_t slot_base[2]; /**< Absolute mapped bases of A and B for XIP. */
    const uff_floor_t* floor;
    /** Validate entry vectors from the authenticated source against its
     * signed execution address. Return IO for transient port failures. */
    uff_status_t (*validate_entry)(void* context, const uff_partition_t* source,
                                   const uff_image_t* verified);
    void* entry_context;
    uint32_t
        required_envelope_size; /**< Zero permits a variable reservation. */
    uint32_t layout_revision; /**< Bump for physical remapping or migration. */
} uff_engine_config_t;

/** Public status fields. Received bytes beyond durable_offset are volatile. */
typedef struct {
    uint64_t transaction_id;
    uint64_t total_size;
    uint64_t durable_offset;
    uint64_t received_offset;
    uint64_t install_offset;
    uint32_t attempts;
    uint32_t security_floor;
    uff_phase_t phase;
    uff_result_t last_result;
    uff_slot_role_t confirmed_slot;
    uff_slot_role_t download_slot;
    bool has_confirmed;
    bool recovery_requested;
} uff_update_status_t;

/** Caller-allocated state. Only the engine may modify the mirror and scratch.
 */
typedef struct {
    const uff_engine_config_t* config;
    const uff_partition_t* slots[2];
    const uff_partition_t* scratch;
    uff_update_status_t status;
    uint8_t candidate_digest[UFF_IMAGE_DIGEST_SIZE];
    uint8_t confirmed_digest[UFF_IMAGE_DIGEST_SIZE];
    uint32_t candidate_counter;
    uint8_t swap_step;
    uint8_t buffer[UFF_UPDATE_BUFFER_SIZE];
    uint64_t geometry_id;
    bool source_checked;
    bool open;
} uff_engine_t;

/**
 * \brief           Validate the board layout and recover committed progress.
 * \details         Erased journals start unenrolled. Corrupt journals fail
 *                  closed, including a committed record with inconsistent
 * phase, slot or progress. Treat storage mutation failures as requiring open
 *                  again, as their durable outcome may be uncertain. One
 *                  owner must serialize engine calls and its storage ports.
 */
uff_status_t uff_engine_open(uff_engine_t* engine,
                             const uff_engine_config_t* config);

/** Open a monotonic nonzero transaction with its complete signed envelope. */
uff_status_t uff_update_begin(uff_engine_t* engine, uint64_t transaction_id,
                              const uint8_t* envelope, size_t length);

/** Write image bytes starting at offset zero, including the signed envelope. */
uff_status_t uff_update_write(uff_engine_t* engine, uint64_t transaction_id,
                              uint64_t offset, const uint8_t* data,
                              size_t length);

/** Re-read the durable full image and commit READY after authentication. */
uff_status_t uff_update_end(uff_engine_t* engine, uint64_t transaction_id);

/**
 * \brief           Sync and authenticate an application-staged inactive image.
 * \details         The application must relinquish the slot before this call.
 *                  Replaying an accepted staging request leaves media intact.
 */
uff_status_t uff_update_set_pending(uff_engine_t* engine,
                                    uint64_t transaction_id,
                                    uff_slot_role_t staged_slot);

/** Re-authenticate before authorizing the destructive install or XIP switch. */
uff_status_t uff_update_activate(uff_engine_t* engine, uint64_t transaction_id);

/**
 * \brief           Advance one journaled sector operation or lifecycle commit.
 * \return          AGAIN when another step is needed, OK when quiescent.
 */
uff_status_t uff_engine_step(uff_engine_t* engine);

/** Abort only while downloading or ready. Replay is idempotent. */
uff_status_t uff_update_abort(uff_engine_t* engine, uint64_t transaction_id);

/** Snapshot current in-memory receive offset and persistent transaction facts.
 */
uff_status_t uff_update_status(const uff_engine_t* engine,
                               uff_update_status_t* status);

#ifdef __cplusplus
}
#endif
#endif
