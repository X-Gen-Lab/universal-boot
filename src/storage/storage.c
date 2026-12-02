/**
 * \file            storage.c
 * \brief           Enforce the physical bounds of product partition maps.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/storage.h"

static uff_status_t partition_check(const uff_partition_t* partition) {
    if (!partition || !partition->device || !partition->device->ops) {
        return UFF_ERR_ARGUMENT;
    }
    const uff_storage_t* device = partition->device;
    const uff_storage_ops_t* ops = device->ops;
    const uint32_t valid = UFF_PARTITION_WRITABLE | UFF_PARTITION_PROTECTED |
                           UFF_PARTITION_STATE |
                           UFF_PARTITION_STATE_APPEND_SAFE;
    if (!ops->read || !ops->sector || !device->info.capacity ||
        !device->info.program_unit || !partition->size ||
        (partition->flags & ~valid)) {
        return UFF_ERR_LAYOUT;
    }
    const uint32_t journal = UFF_PARTITION_STATE | UFF_PARTITION_WRITABLE;
    if ((partition->flags & UFF_PARTITION_STATE_APPEND_SAFE) &&
        (partition->flags & journal) != journal) {
        return UFF_ERR_LAYOUT;
    }
    if (partition->offset > device->info.capacity ||
        partition->size > device->info.capacity - partition->offset) {
        return UFF_ERR_RANGE;
    }
    if (partition->flags & UFF_PARTITION_WRITABLE) {
        if (partition->flags & UFF_PARTITION_PROTECTED) {
            return UFF_ERR_LAYOUT;
        }
        if (!ops->program || !ops->erase || !ops->sync) {
            return UFF_ERR_LAYOUT;
        }
        if (partition->offset % device->info.program_unit ||
            partition->size % device->info.program_unit) {
            return UFF_ERR_ALIGNMENT;
        }
    }
    return UFF_OK;
}

static uff_status_t access_check(const uff_partition_t* partition,
                                 uint64_t offset, uint64_t length,
                                 bool writable) {
    uff_status_t result = partition_check(partition);
    if (result != UFF_OK) {
        return result;
    }
    if (writable && !(partition->flags & UFF_PARTITION_WRITABLE)) {
        return UFF_ERR_ACCESS;
    }
    if (offset > partition->size || length > partition->size - offset) {
        return UFF_ERR_RANGE;
    }
    return UFF_OK;
}

uff_status_t uff_partition_sector(const uff_partition_t* partition,
                                  uint64_t offset, uff_sector_t* sector) {
    if (!sector) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t result = access_check(partition, offset, 1, false);
    if (result != UFF_OK) {
        return result;
    }
    const uff_storage_t* device = partition->device;
    const uint64_t address = partition->offset + offset;
    uff_sector_t found = {0};
    result = device->ops->sector(device->context, address, &found);
    if (result != UFF_OK) {
        return result;
    }
    if (found.offset > address || found.size <= address - found.offset ||
        found.size > device->info.capacity - found.offset) {
        return UFF_ERR_LAYOUT;
    }
    if (found.offset < partition->offset) {
        return UFF_ERR_ALIGNMENT;
    }
    found.offset -= partition->offset;
    if (found.size > partition->size - found.offset) {
        return UFF_ERR_ALIGNMENT;
    }
    *sector = found;
    return UFF_OK;
}

static uff_status_t whole_sectors(const uff_partition_t* partition,
                                  uint64_t offset, uint64_t length) {
    while (length > 0) {
        uff_sector_t sector;
        uff_status_t result = uff_partition_sector(partition, offset, &sector);
        if (result != UFF_OK) {
            return result;
        }
        if (sector.offset != offset || sector.size > length) {
            return UFF_ERR_ALIGNMENT;
        }
        if (sector.size % partition->device->info.program_unit) {
            return UFF_ERR_LAYOUT;
        }
        offset += sector.size;
        length -= sector.size;
    }
    return UFF_OK;
}

uff_status_t uff_partitions_validate(const uff_partition_t* const* partitions,
                                     size_t count) {
    if (!partitions || !count) {
        return UFF_ERR_ARGUMENT;
    }
    for (size_t i = 0; i < count; ++i) {
        const uff_partition_t* p = partitions[i];
        uff_status_t result = partition_check(p);
        if (result != UFF_OK) {
            return result;
        }
        for (size_t j = 0; j < i; ++j) {
            const uff_partition_t* q = partitions[j];
            if (p->device == q->device) {
                if (p->offset < q->offset + q->size &&
                    q->offset < p->offset + p->size) {
                    return UFF_ERR_LAYOUT;
                }
            } else if (p->device->ops == q->device->ops &&
                       p->device->context == q->device->context) {
                /* One physical address space must have one canonical view. */
                return UFF_ERR_LAYOUT;
            }
        }
        if (p->flags & UFF_PARTITION_WRITABLE) {
            result = whole_sectors(p, 0, p->size);
            if (result != UFF_OK) {
                return result;
            }
        }
    }
    return UFF_OK;
}

static bool known_role(uff_slot_role_t role) {
    return role == UFF_SLOT_PRIMARY || role == UFF_SLOT_SECONDARY ||
           role == UFF_SLOT_RECOVERY || role == UFF_SLOT_SCRATCH;
}

uff_status_t uff_layout_validate(const uff_layout_t* layout) {
    if (!layout || (layout->slot_count && !layout->slots)) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t result =
        uff_partitions_validate(layout->partitions, layout->partition_count);
    if (result != UFF_OK) {
        return result;
    }
    for (size_t i = 0; i < layout->slot_count; ++i) {
        const uff_slot_t* slot = &layout->slots[i];
        if (!known_role(slot->role) || !slot->partition) {
            return UFF_ERR_LAYOUT;
        }
        size_t p = 0;
        while (p < layout->partition_count &&
               slot->partition != layout->partitions[p]) {
            ++p;
        }
        if (p == layout->partition_count ||
            (slot->partition->flags &
             (UFF_PARTITION_PROTECTED | UFF_PARTITION_STATE))) {
            return UFF_ERR_LAYOUT;
        }
        for (size_t j = 0; j < i; ++j) {
            if (slot->role == layout->slots[j].role ||
                slot->partition == layout->slots[j].partition) {
                return UFF_ERR_LAYOUT;
            }
        }
    }
    return UFF_OK;
}

uff_status_t uff_slot_find(const uff_layout_t* layout, uff_slot_role_t role,
                           const uff_partition_t** partition) {
    if (!partition) {
        return UFF_ERR_ARGUMENT;
    }
    *partition = NULL;
    if (!known_role(role)) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t result = uff_layout_validate(layout);
    if (result != UFF_OK) {
        return result;
    }
    for (size_t i = 0; i < layout->slot_count; ++i) {
        if (layout->slots[i].role == role) {
            *partition = layout->slots[i].partition;
            return UFF_OK;
        }
    }
    return UFF_ERR_NOT_FOUND;
}

uff_status_t uff_partition_read(const uff_partition_t* partition,
                                uint64_t offset, void* data, size_t length) {
    uff_status_t result = access_check(partition, offset, length, false);
    if (result != UFF_OK || !length) {
        return result;
    }
    if (!data) {
        return UFF_ERR_ARGUMENT;
    }
    return partition->device->ops->read(
        partition->device->context, partition->offset + offset, data, length);
}

uff_status_t uff_partition_program(const uff_partition_t* partition,
                                   uint64_t offset, const void* data,
                                   size_t length) {
    uff_status_t result = access_check(partition, offset, length, true);
    if (result != UFF_OK || !length) {
        return result;
    }
    if (!data) {
        return UFF_ERR_ARGUMENT;
    }
    const uff_storage_t* device = partition->device;
    const uint64_t address = partition->offset + offset;
    if (address % device->info.program_unit ||
        length % device->info.program_unit) {
        return UFF_ERR_ALIGNMENT;
    }
    return device->ops->program(device->context, address, data, length);
}

uff_status_t uff_partition_erase(const uff_partition_t* partition,
                                 uint64_t offset, uint64_t length) {
    uff_status_t result = access_check(partition, offset, length, true);
    if (result != UFF_OK || !length) {
        return result;
    }
    result = whole_sectors(partition, offset, length);
    if (result != UFF_OK) {
        return result;
    }
    return partition->device->ops->erase(partition->device->context,
                                         partition->offset + offset, length);
}

uff_status_t uff_partition_sync(const uff_partition_t* partition) {
    uff_status_t result = access_check(partition, 0, 0, true);
    if (result != UFF_OK) {
        return result;
    }
    return partition->device->ops->sync(partition->device->context);
}
