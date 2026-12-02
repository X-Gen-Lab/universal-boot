/**
 * \file            storage.h
 * \brief           Synchronous storage, partition and logical slot contracts.
 * \author          X-Gen-Lab
 */
#ifndef UFF_STORAGE_H
#define UFF_STORAGE_H

#include "uff/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A physical erase sector, in bytes relative to its containing view. */
typedef struct {
    uint64_t offset;
    uint64_t size;
} uff_sector_t;

/** Immutable device facts supplied by the storage owner. */
typedef struct {
    uint64_t capacity;
    uint32_t program_unit;
    uint8_t erased_value;
    bool memory_mapped;
    bool executable;
    bool read_while_write;
} uff_storage_info_t;

/**
 * \brief           Physical operations in device-relative byte offsets.
 * \details         Callbacks are synchronous and retain no caller buffers.
 *                  sector must describe the entire sector containing offset.
 *                  Geometry stays immutable for the duration of all calls.
 *                  erase receives a union of complete physical sectors.
 *                  An I/O failure may leave a partially modified medium.
 *                  sync makes earlier successful writes durable or reports
 *                  failure. A synchronous NOR port may provide a no-op sync
 *                  if its successful writes are already physically durable.
 */
typedef struct {
    uff_status_t (*read)(void* context, uint64_t offset, void* data,
                         size_t length);
    uff_status_t (*program)(void* context, uint64_t offset, const void* data,
                            size_t length);
    uff_status_t (*erase)(void* context, uint64_t offset, uint64_t length);
    uff_status_t (*sync)(void* context);
    uff_status_t (*sector)(void* context, uint64_t offset,
                           uff_sector_t* sector);
} uff_storage_ops_t;

/** Canonical statically owned view of one physical address space. */
typedef struct {
    const uff_storage_ops_t* ops;
    void* context;
    uff_storage_info_t info;
} uff_storage_t;

/** All partitions permit reads. Protected partitions must be read-only. */
enum {
    UFF_PARTITION_READ_ONLY = 0,
    UFF_PARTITION_WRITABLE = 1,
    UFF_PARTITION_PROTECTED = 2,
    UFF_PARTITION_STATE = 4,
    /** Journal only. An erased-looking unit remains programmable after a cut.
     */
    UFF_PARTITION_STATE_APPEND_SAFE = 8
};

/** Immutable product-owned partition. Its interval is [offset, offset+size). */
typedef struct {
    const uff_storage_t* device;
    uint64_t offset;
    uint64_t size;
    uint32_t flags;
} uff_partition_t;

typedef enum {
    UFF_SLOT_PRIMARY = 0,
    UFF_SLOT_SECONDARY,
    UFF_SLOT_RECOVERY,
    UFF_SLOT_SCRATCH
} uff_slot_role_t;

typedef struct {
    uff_slot_role_t role;
    const uff_partition_t* partition;
} uff_slot_t;

typedef struct {
    const uff_partition_t* const* partitions;
    size_t partition_count;
    const uff_slot_t* slots;
    size_t slot_count;
} uff_layout_t;

/**
 * \brief           Validate an entire product partition map before use.
 * \details         Rejects overlaps, ambiguous device aliases, invalid rights
 *                  and writable regions sharing any physical erase sector.
 *                  The product must use one storage view per physical medium
 *                  and include all protected regions in this map.
 */
uff_status_t uff_partitions_validate(const uff_partition_t* const* partitions,
                                     size_t count);

/** Validate partitions, unique logical slot roles and their distinct bindings.
 */
uff_status_t uff_layout_validate(const uff_layout_t* layout);

/** Resolve one logical role after validating the complete immutable layout. */
uff_status_t uff_slot_find(const uff_layout_t* layout, uff_slot_role_t role,
                           const uff_partition_t** partition);

/**
 * \brief           Read bytes at a partition-relative offset.
 * \details         Zero length at the end is valid and touches no storage.
 *                  On I/O failure discard the destination buffer.
 */
uff_status_t uff_partition_read(const uff_partition_t* partition,
                                uint64_t offset, void* data, size_t length);

/**
 * \brief           Program complete, aligned units inside a writable region.
 * \details         An I/O failure can leave a prefix physically programmed.
 *                  The caller serializes media access and supplies recovery.
 */
uff_status_t uff_partition_program(const uff_partition_t* partition,
                                   uint64_t offset, const void* data,
                                   size_t length);

/**
 * \brief           Erase whole sectors inside a writable region.
 * \details         Every sector in a nonempty request is checked before the
 *                  first side effect. Device failures may leave partial data.
 */
uff_status_t uff_partition_erase(const uff_partition_t* partition,
                                 uint64_t offset, uint64_t length);

/** Make preceding successful mutations on this writable medium durable. */
uff_status_t uff_partition_sync(const uff_partition_t* partition);

/**
 * \brief           Query the containing sector in partition-relative bytes.
 * \return          ALIGNMENT if the full sector does not fit this view.
 */
uff_status_t uff_partition_sector(const uff_partition_t* partition,
                                  uint64_t offset, uff_sector_t* sector);

#ifdef __cplusplus
}
#endif
#endif
