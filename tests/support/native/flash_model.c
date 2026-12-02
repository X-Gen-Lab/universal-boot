/**
 * \file            flash_model.c
 * \brief           Native flash with nonuniform sectors and torn operations.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "flash_model.h"

#include <string.h>

static bool cut(uff_flash_model_t* model, uff_flash_event_t event) {
    if (!model->powered) {
        return true;
    }
    if (model->armed && (event == model->fault_event ||
                         (model->fault_event == UFF_FLASH_MUTATION &&
                          event != UFF_FLASH_READ))) {
        if (!model->remaining) {
            model->powered = false;
            return true;
        }
        --model->remaining;
    }
    return false;
}

static bool in_range(const uff_flash_model_t* model, uint64_t offset,
                     uint64_t length) {
    return offset <= model->capacity && length <= model->capacity - offset;
}

static uff_status_t read_bytes(void* context, uint64_t offset, void* data,
                               size_t length) {
    uff_flash_model_t* model = context;
    if ((!data && length) || !in_range(model, offset, length)) {
        return UFF_ERR_RANGE;
    }
    uint8_t* dst = data;
    for (size_t i = 0; i < length; ++i) {
        if (cut(model, UFF_FLASH_READ)) {
            return UFF_ERR_IO;
        }
        dst[i] = model->bytes[(size_t)offset + i];
    }
    return UFF_OK;
}

static uff_status_t program(void* context, uint64_t offset, const void* data,
                            size_t length) {
    uff_flash_model_t* model = context;
    if ((!data && length) || !in_range(model, offset, length)) {
        return UFF_ERR_RANGE;
    }
    if (!model->powered) {
        return UFF_ERR_IO;
    }
    const uff_storage_info_t* info = &model->device.info;
    if (offset % info->program_unit || length % info->program_unit) {
        return UFF_ERR_ALIGNMENT;
    }
    if (model->consumed_units) {
        size_t first = (size_t)offset / info->program_unit;
        for (size_t i = 0; i < length / info->program_unit; ++i) {
            if (model->consumed_units[first + i]) {
                return UFF_ERR_PROGRAM;
            }
        }
    }
    const uint8_t* src = data;
    uint8_t* dst = model->bytes + (size_t)offset;
    for (size_t i = 0; i < length; ++i) {
        const uint8_t old_bits = dst[i] ^ info->erased_value;
        const uint8_t new_bits = src[i] ^ info->erased_value;
        if (old_bits & (uint8_t)~new_bits) {
            return UFF_ERR_PROGRAM;
        }
    }
    for (size_t i = 0; i < length; ++i) {
        if (model->consumed_units && i % info->program_unit == 0) {
            model->consumed_units[((size_t)offset + i) / info->program_unit] =
                1;
        }
        if (cut(model, UFF_FLASH_PROGRAM)) {
            return UFF_ERR_IO;
        }
        dst[i] = src[i];
        ++model->programmed_bytes;
    }
    return UFF_OK;
}

static uff_status_t sector_at(void* context, uint64_t offset,
                              uff_sector_t* sector) {
    const uff_flash_model_t* model = context;
    if (!sector || offset >= model->capacity) {
        return UFF_ERR_RANGE;
    }
    uint64_t base = 0;
    for (size_t i = 0; i < model->sector_count; ++i) {
        uint32_t size = model->sector_sizes[i];
        if (offset - base < size) {
            sector->offset = base;
            sector->size = size;
            return UFF_OK;
        }
        base += size;
    }
    return UFF_ERR_LAYOUT;
}

static uff_status_t erase(void* context, uint64_t offset, uint64_t length) {
    uff_flash_model_t* model = context;
    if (!in_range(model, offset, length)) {
        return UFF_ERR_RANGE;
    }
    if (!model->powered) {
        return UFF_ERR_IO;
    }
    if (!length) {
        return UFF_OK;
    }
    uff_sector_t first;
    uff_sector_t last;
    if (sector_at(model, offset, &first) != UFF_OK ||
        sector_at(model, offset + length - 1, &last) != UFF_OK ||
        offset != first.offset || offset + length != last.offset + last.size) {
        return UFF_ERR_ALIGNMENT;
    }
    uint64_t base = 0;
    for (size_t i = 0; i < model->sector_count && base < offset + length; ++i) {
        uint32_t size = model->sector_sizes[i];
        if (base >= offset) {
            if (model->erase_attempts) {
                ++model->erase_attempts[i];
            }
            for (uint32_t j = 0; j < size; ++j) {
                if (cut(model, UFF_FLASH_ERASE)) {
                    return UFF_ERR_IO;
                }
                model->bytes[(size_t)base + j] =
                    model->device.info.erased_value;
                ++model->erased_bytes;
            }
            if (model->consumed_units) {
                size_t unit = model->device.info.program_unit;
                memset(model->consumed_units + (size_t)base / unit, 0,
                       size / unit);
            }
        }
        base += size;
    }
    return UFF_OK;
}

static uff_status_t sync_media(void* context) {
    uff_flash_model_t* model = context;
    if (cut(model, UFF_FLASH_SYNC)) {
        return UFF_ERR_IO;
    }
    ++model->sync_count;
    return UFF_OK;
}

static const uff_storage_ops_t s_ops = {read_bytes, program, erase, sync_media,
                                        sector_at};

uff_status_t uff_flash_model_init(uff_flash_model_t* model, uint8_t* bytes,
                                  size_t capacity, const uint32_t* sector_sizes,
                                  size_t sector_count, uint32_t program_unit,
                                  uint8_t erased_value,
                                  uint64_t* erase_attempts) {
    if (!model || !bytes || !capacity || !sector_sizes || !sector_count ||
        !program_unit) {
        return UFF_ERR_ARGUMENT;
    }
    size_t used = 0;
    for (size_t i = 0; i < sector_count; ++i) {
        if (!sector_sizes[i] || sector_sizes[i] % program_unit ||
            sector_sizes[i] > capacity - used) {
            return UFF_ERR_LAYOUT;
        }
        used += sector_sizes[i];
    }
    if (used != capacity) {
        return UFF_ERR_LAYOUT;
    }
    *model = (uff_flash_model_t){0};
    model->bytes = bytes;
    model->capacity = capacity;
    model->sector_sizes = sector_sizes;
    model->sector_count = sector_count;
    model->erase_attempts = erase_attempts;
    model->device = (uff_storage_t){
        &s_ops,
        model,
        {capacity, program_unit, erased_value, false, false, false}};
    model->powered = true;
    return UFF_OK;
}

void uff_flash_model_cut_after(uff_flash_model_t* model,
                               uff_flash_event_t event, uint64_t permitted) {
    model->fault_event = event;
    model->remaining = permitted;
    model->armed = true;
}

uff_status_t uff_flash_model_once_per_erase(uff_flash_model_t* model,
                                            uint8_t* consumed, size_t count) {
    if (!model || !consumed || !model->device.info.program_unit ||
        count != model->capacity / model->device.info.program_unit) {
        return UFF_ERR_ARGUMENT;
    }
    model->consumed_units = consumed;
    return UFF_OK;
}

void uff_flash_model_reset(uff_flash_model_t* model) {
    model->armed = false;
    model->remaining = 0;
    model->powered = true;
}

uff_status_t uff_flash_model_corrupt(uff_flash_model_t* model, size_t offset,
                                     uint8_t mask) {
    if (!model || offset >= model->capacity) {
        return UFF_ERR_RANGE;
    }
    model->bytes[offset] ^= mask;
    return UFF_OK;
}
