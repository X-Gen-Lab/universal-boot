/**
 * \file            state.c
 * \brief           Encode and commit portable snapshots across two erase areas.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/state.h"

#include <string.h>

enum {
    HEADER_SIZE = 20,
    CRC_OFFSET = 16,
    COMPARE_CHUNK = 64,
    ERASE_CHECK_CHUNK = 256
};
static const uint8_t s_magic[] = {'U', 'F', 'S', '1'};

typedef struct {
    uint32_t marker_offset;
    uint32_t marker_size;
    uint32_t stride;
} record_geometry_t;

typedef struct {
    unsigned page;
    uint64_t offset;
    uint64_t sequence;
    uint32_t length;
    uint32_t header_crc;
    uint32_t crc;
} record_t;

/* Reserve NOT_FOUND exclusively for an inspected, wholly erased journal. */
static uff_status_t media_status(uff_status_t status) {
    return status == UFF_ERR_NOT_FOUND ? UFF_ERR_IO : status;
}

static uint32_t rounded(uint32_t size, uint32_t unit) {
    return ((size + unit - 1U) / unit) * unit;
}

static record_geometry_t geometry(const uff_partition_t* partition) {
    uint32_t unit = partition->device->info.program_unit;
    uint32_t body = rounded(HEADER_SIZE + UFF_STATE_MAX_PAYLOAD, unit);
    uint32_t marker = rounded(4, unit);
    return (record_geometry_t){body, marker, body + marker};
}

uff_status_t uff_state_validate(const uff_state_t* state) {
    if (!state) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t status = uff_partitions_validate(state->pages, 2);
    if (status != UFF_OK) {
        return status;
    }
    for (unsigned page = 0; page < 2; ++page) {
        const uff_partition_t* partition = state->pages[page];
        if (!(partition->flags & UFF_PARTITION_WRITABLE) ||
            !(partition->flags & UFF_PARTITION_STATE)) {
            return UFF_ERR_ACCESS;
        }
        if (partition->device->info.program_unit > UFF_STATE_MAX_PROGRAM_UNIT) {
            return UFF_ERR_UNSUPPORTED;
        }
        if (partition->size < geometry(partition).stride) {
            return UFF_ERR_CAPACITY;
        }
    }
    return UFF_OK;
}

static uint64_t get_le(const uint8_t* data, unsigned width) {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
        value |= (uint64_t)data[i] << (8U * i);
    }
    return value;
}

static void put_le(uint8_t* data, uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) {
        data[i] = (uint8_t)(value >> (8U * i));
    }
}

static uint32_t crc_update(uint32_t crc, const uint8_t* bytes, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return crc;
}

/* A partial program cannot complete the marker by leaving erased padding. */
static uint8_t marker_byte(const uff_partition_t* p) {
    return p->device->info.erased_value ^ UINT8_C(0xa5);
}

/* Return false at the first dirty byte, including unusual erased values. */
static bool is_filled(const uint8_t* block, size_t size, uint8_t value) {
    for (size_t i = 0; i < size; ++i) {
        if (block[i] != value) {
            return false;
        }
    }
    return true;
}

static uff_status_t check_bytes(const uff_partition_t* partition,
                                uint64_t offset, uint64_t length,
                                const uint8_t* expected, uint8_t fill,
                                bool* equal) {
    uint8_t block[COMPARE_CHUNK];
    *equal = false;
    while (length) {
        size_t count = length < sizeof(block) ? (size_t)length : sizeof(block);
        uff_status_t status =
            uff_partition_read(partition, offset, block, count);
        if (status != UFF_OK) {
            return status;
        }
        if (expected) {
            if (memcmp(block, expected, count) != 0) {
                return UFF_OK;
            }
            expected += count;
        } else if (!is_filled(block, count, fill)) {
            return UFF_OK;
        }
        length -= count;
        offset += count;
    }
    *equal = true;
    return UFF_OK;
}

/* Verify every byte, including a short tail. Whole erase areas can be 128 KiB.
 * The larger buffer is used outside the record-programming call stack. */
static uff_status_t check_erased_page(const uff_partition_t* page,
                                      bool* blank) {
    uint8_t block[ERASE_CHECK_CHUNK];
    *blank = false;
    for (uint64_t offset = 0; offset < page->size;) {
        uint64_t remaining = page->size - offset;
        size_t count =
            remaining < sizeof(block) ? (size_t)remaining : sizeof(block);
        uff_status_t status = uff_partition_read(page, offset, block, count);
        if (status != UFF_OK ||
            !is_filled(block, count, page->device->info.erased_value)) {
            return status;
        }
        offset += count;
    }
    *blank = true;
    return UFF_OK;
}

static uff_status_t inspect(const uff_partition_t* partition,
                            record_geometry_t form, uint64_t offset,
                            record_t* record, bool* valid) {
    uint8_t header[HEADER_SIZE];
    uint8_t block[COMPARE_CHUNK];
    bool complete;
    *valid = false;
    uff_status_t status =
        check_bytes(partition, offset + form.marker_offset, form.marker_size,
                    NULL, marker_byte(partition), &complete);
    if (status != UFF_OK || !complete) {
        return status;
    }
    status = uff_partition_read(partition, offset, header, sizeof(header));
    if (status != UFF_OK) {
        return status;
    }
    uint32_t length = (uint32_t)get_le(header + 4, 4);
    uint64_t sequence = get_le(header + 8, 8);
    if (memcmp(header, s_magic, sizeof(s_magic)) ||
        length > UFF_STATE_MAX_PAYLOAD || !sequence) {
        return UFF_OK;
    }
    uint32_t header_crc = crc_update(UINT32_MAX, header, CRC_OFFSET);
    uint32_t crc = header_crc;
    for (uint32_t cursor = 0; cursor < length;) {
        uint32_t count = length - cursor;
        if (count > sizeof(block)) {
            count = sizeof(block);
        }
        status = uff_partition_read(partition, offset + HEADER_SIZE + cursor,
                                    block, count);
        if (status != UFF_OK) {
            return status;
        }
        crc = crc_update(crc, block, count);
        cursor += count;
    }
    if (~crc == (uint32_t)get_le(header + CRC_OFFSET, 4)) {
        record->offset = offset;
        record->sequence = sequence;
        record->length = length;
        record->header_crc = header_crc;
        record->crc = crc;
        *valid = true;
    }
    return UFF_OK;
}

static uff_status_t scan(const uff_state_t* state, record_t* latest) {
    uff_status_t status = uff_state_validate(state);
    if (status != UFF_OK) {
        return status;
    }
    *latest = (record_t){0};
    for (unsigned page = 0; page < 2; ++page) {
        const uff_partition_t* partition = state->pages[page];
        record_geometry_t form = geometry(partition);
        for (uint64_t offset = 0; partition->size - offset >= form.stride;
             offset += form.stride) {
            record_t candidate = {.page = page};
            bool valid;
            status = inspect(partition, form, offset, &candidate, &valid);
            if (status != UFF_OK) {
                return status;
            }
            if (valid) {
                if (candidate.sequence == latest->sequence) {
                    return UFF_ERR_FORMAT;
                }
                if (candidate.sequence > latest->sequence) {
                    *latest = candidate;
                }
            }
        }
    }
    if (latest->sequence) {
        return UFF_OK;
    }
    /* Never infer factory-new state from invalid or partially erased bytes. */
    for (unsigned page = 0; page < 2; ++page) {
        const uff_partition_t* partition = state->pages[page];
        bool blank;
        status = check_erased_page(partition, &blank);
        if (status != UFF_OK) {
            return status;
        }
        if (!blank) {
            return UFF_ERR_FORMAT;
        }
    }
    return UFF_OK;
}

uff_status_t uff_state_load(const uff_state_t* state, void* data,
                            size_t capacity, size_t* length,
                            uint64_t* sequence) {
    if (!length || !sequence || (!data && capacity)) {
        return UFF_ERR_ARGUMENT;
    }
    *length = 0;
    *sequence = 0;
    record_t latest;
    uff_status_t status = media_status(scan(state, &latest));
    if (status != UFF_OK) {
        return status;
    }
    if (!latest.sequence) {
        return UFF_ERR_NOT_FOUND;
    }
    if (capacity >= latest.length) {
        status = uff_partition_read(state->pages[latest.page],
                                    latest.offset + HEADER_SIZE, data,
                                    latest.length);
        if (status != UFF_OK) {
            return media_status(status);
        }
        /* Check the bytes actually returned to the caller against the CRC of
         * the selected record. The port may disagree between successful reads.
         */
        if (crc_update(latest.header_crc, data, latest.length) != latest.crc) {
            return UFF_ERR_IO;
        }
    }
    *length = latest.length;
    *sequence = latest.sequence;
    return capacity < latest.length ? UFF_ERR_CAPACITY : UFF_OK;
}

static uff_status_t prepare_page(const uff_partition_t* p) {
    bool blank;
    uff_status_t status;
    if (p->flags & UFF_PARTITION_STATE_APPEND_SAFE) {
        status = check_erased_page(p, &blank);
        if (status != UFF_OK || blank) {
            return status;
        }
    }
    /* Erased data alone cannot attest that an ECC program unit is fresh. */
    status = uff_partition_erase(p, 0, p->size);
    if (status != UFF_OK) {
        return status;
    }
    status = uff_partition_sync(p);
    if (status != UFF_OK) {
        return status;
    }
    status = check_erased_page(p, &blank);
    return status == UFF_OK && !blank ? UFF_ERR_IO : status;
}

/* On entry the caller has already selected the alternate erase area. */
static uff_status_t choose_destination(const uff_state_t* state,
                                       const record_t* latest,
                                       const uff_partition_t** destination,
                                       uint64_t* offset) {
    const uff_partition_t* active = state->pages[latest->page];
    if (latest->sequence && (active->flags & UFF_PARTITION_STATE_APPEND_SAFE)) {
        record_geometry_t form = geometry(active);
        for (uint64_t next = latest->offset + form.stride;
             active->size - next >= form.stride; next += form.stride) {
            bool blank;
            uff_status_t status =
                check_bytes(active, next, form.stride, NULL,
                            active->device->info.erased_value, &blank);
            if (status != UFF_OK) {
                return status;
            }
            if (blank) {
                *destination = active;
                *offset = next;
                return UFF_OK;
            }
        }
    }
    return prepare_page(*destination);
}

static uff_status_t append(const uff_partition_t* partition, uint64_t offset,
                           uint64_t sequence, const uint8_t* bytes,
                           uint32_t length) {
    uint8_t body[HEADER_SIZE + UFF_STATE_MAX_PAYLOAD +
                 UFF_STATE_MAX_PROGRAM_UNIT - 1];
    const uint32_t unit = partition->device->info.program_unit;
    uint32_t size = rounded(HEADER_SIZE + length, unit);
    memset(body, partition->device->info.erased_value, size);
    memcpy(body, s_magic, sizeof(s_magic));
    put_le(body + 4, length, 4);
    put_le(body + 8, sequence, 8);
    if (length) {
        memcpy(body + HEADER_SIZE, bytes, length);
    }
    uint32_t crc = crc_update(UINT32_MAX, body, CRC_OFFSET);
    crc = crc_update(crc, body + HEADER_SIZE, length);
    put_le(body + CRC_OFFSET, ~crc, 4);
    uff_status_t status = uff_partition_program(partition, offset, body, size);
    if (status != UFF_OK) {
        return status;
    }
    status = uff_partition_sync(partition);
    if (status != UFF_OK) {
        return status;
    }
    bool match;
    status = check_bytes(partition, offset, size, body, 0, &match);
    if (status != UFF_OK || !match) {
        return status == UFF_OK ? UFF_ERR_IO : status;
    }
    record_geometry_t form = geometry(partition);
    memset(body, marker_byte(partition), form.marker_size);
    offset += form.marker_offset;
    status = uff_partition_program(partition, offset, body, form.marker_size);
    if (status != UFF_OK) {
        return status;
    }
    status = uff_partition_sync(partition);
    if (status != UFF_OK) {
        return status;
    }
    status = check_bytes(partition, offset, form.marker_size, body, 0, &match);
    return status == UFF_OK && !match ? UFF_ERR_IO : status;
}

uff_status_t uff_state_store(const uff_state_t* state, const void* data,
                             size_t length) {
    if (!data && length) {
        return UFF_ERR_ARGUMENT;
    }
    if (length > UFF_STATE_MAX_PAYLOAD) {
        return UFF_ERR_CAPACITY;
    }
    record_t latest;
    uff_status_t status = media_status(scan(state, &latest));
    if (status != UFF_OK) {
        return status;
    }
    if (latest.sequence && latest.length == length) {
        bool same;
        status =
            check_bytes(state->pages[latest.page], latest.offset + HEADER_SIZE,
                        length, data, 0, &same);
        if (status != UFF_OK || same) {
            return media_status(status);
        }
    }
    if (latest.sequence == UINT64_MAX) {
        return UFF_ERR_CAPACITY;
    }
    const unsigned alternate = latest.sequence ? 1U - latest.page : 0U;
    const uff_partition_t* partition = state->pages[alternate];
    uint64_t offset = 0;
    status =
        media_status(choose_destination(state, &latest, &partition, &offset));
    if (status != UFF_OK) {
        return status;
    }
    return media_status(
        append(partition, offset, latest.sequence + 1, data, (uint32_t)length));
}
