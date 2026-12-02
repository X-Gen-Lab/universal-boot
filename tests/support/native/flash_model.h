/**
 * \file            flash_model.h
 * \brief           Caller-owned deterministic native flash and power-cut model.
 * \author          X-Gen-Lab
 */
#ifndef UFF_FLASH_MODEL_H
#define UFF_FLASH_MODEL_H

#include "uff/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UFF_FLASH_READ,
    UFF_FLASH_PROGRAM,
    UFF_FLASH_ERASE,
    UFF_FLASH_SYNC,
    UFF_FLASH_MUTATION
} uff_flash_event_t;

/** Physical bytes, sector map and optional per-sector wear belong to caller. */
typedef struct {
    uff_storage_t device;
    uint8_t* bytes;
    size_t capacity;
    const uint32_t* sector_sizes;
    size_t sector_count;
    uint64_t* erase_attempts;
    uint8_t* consumed_units;
    uint64_t programmed_bytes;
    uint64_t erased_bytes;
    uint64_t sync_count;
    uint64_t remaining;
    uff_flash_event_t fault_event;
    bool armed;
    bool powered;
} uff_flash_model_t;

/** Attach to existing bytes and optional counters without formatting them. */
uff_status_t uff_flash_model_init(uff_flash_model_t* model, uint8_t* bytes,
                                  size_t capacity, const uint32_t* sector_sizes,
                                  size_t sector_count, uint32_t program_unit,
                                  uint8_t erased_value,
                                  uint64_t* erase_attempts);

/**
 * \brief           Cut power before the next matching event after permitted.
 * \details         Read/program/erase events count bytes. Sync counts fences.
 *                  MUTATION combines program bytes, erase bytes and fences.
 *                  All I/O fails after the cut until reset restores power.
 */
void uff_flash_model_cut_after(uff_flash_model_t* model,
                               uff_flash_event_t event, uint64_t permitted);

/**
 * \brief           Model media that permits only one program per erased unit.
 * \details         The caller supplies one persistent byte per program unit.
 *                  Zero means available. An interrupted attempt may consume
 *                  a unit while leaving all its visible data bits erased.
 */
uff_status_t uff_flash_model_once_per_erase(uff_flash_model_t* model,
                                            uint8_t* consumed, size_t count);

/** Restore power and discard transient fault state. Media and wear persist. */
void uff_flash_model_reset(uff_flash_model_t* model);

/** Inject a storage fault by flipping the selected backing-byte bits. */
uff_status_t uff_flash_model_corrupt(uff_flash_model_t* model, size_t offset,
                                     uint8_t mask);

#ifdef __cplusplus
}
#endif
#endif
