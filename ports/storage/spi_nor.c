/**
 * \file            spi_nor.c
 * \brief           Single-I/O W25Q64JV read, page program and 4 KiB erase.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/spi_nor.h"

#include <string.h>

#define NOR_CAPACITY UINT32_C(0x800000)
#define NOR_PAGE 256u
#define NOR_SECTOR 4096u

static uff_status_t transfer(const uff_spi_nor_t* port, const uint8_t* cmd,
                             size_t n, const uint8_t* tx, size_t txlen,
                             uint8_t* rx, size_t rxlen) {
    return port->bus->transfer(port->bus->context, cmd, n, tx, txlen, rx,
                               rxlen);
}

static uff_status_t status(const uff_spi_nor_t* port, uint8_t* flags) {
    const uint8_t cmd = 0x05;
    return transfer(port, &cmd, 1, NULL, 0, flags, 1);
}

static uff_status_t ready(const uff_spi_nor_t* port) {
    uint32_t start = port->bus->time_ms(port->bus->context);
    for (;;) {
        uint8_t flags;
        uff_status_t result = status(port, &flags);
        if (result != UFF_OK) {
            return result;
        }
        if ((flags & 1u) == 0) {
            /* Resetting the MCU may leave an externally powered flash
             * suspended. BUSY is then clear, but the write is unfinished.
             */
            const uint8_t read_sr2 = 0x35;
            result = transfer(port, &read_sr2, 1, NULL, 0, &flags, 1);
            if (result == UFF_OK && (flags & 0x80u) != 0) {
                return UFF_ERR_STATE;
            }
            return result;
        }
        if (port->bus->time_ms(port->bus->context) - start >=
            port->timeout_ms) {
            return UFF_ERR_IO;
        }
        if (port->bus->poll != NULL) {
            port->bus->poll(port->bus->context);
        }
    }
}

static uff_status_t enable(const uff_spi_nor_t* port) {
    const uint8_t cmd = 0x06;
    uint8_t flags;
    uff_status_t result = transfer(port, &cmd, 1, NULL, 0, NULL, 0);
    if (result == UFF_OK) {
        result = status(port, &flags);
        if (result == UFF_OK && (flags & 3u) != 2u) {
            result = UFF_ERR_ACCESS;
        }
    }
    return result;
}

static uff_status_t addressed(const uff_spi_nor_t* port, uint8_t opcode,
                              uint64_t offset, const uint8_t* tx, size_t txlen,
                              uint8_t* rx, size_t rxlen) {
    uint8_t cmd[] = {opcode, (uint8_t)(offset >> 16), (uint8_t)(offset >> 8),
                     (uint8_t)offset};
    return transfer(port, cmd, sizeof(cmd), tx, txlen, rx, rxlen);
}

static bool contains(uint64_t offset, uint64_t length) {
    return offset <= NOR_CAPACITY && length <= NOR_CAPACITY - offset;
}

static uff_status_t read_bytes(void* context, uint64_t offset, void* buf,
                               size_t length) {
    uff_spi_nor_t* port = context;
    if (!contains(offset, length)) {
        return UFF_ERR_RANGE;
    }
    uff_status_t result = ready(port);
    if (result == UFF_OK && length != 0) {
        result = addressed(port, 0x03, offset, NULL, 0, buf, length);
    }
    return result;
}

/* The optional source distinguishes an erase readback from a program
 * readback. Before programming, every requested 0-to-1 transition is refused.
 */
static uff_status_t check_bytes(const uff_spi_nor_t* port, uint64_t offset,
                                const uint8_t* expected, size_t length,
                                bool before_program) {
    uint8_t data[64];
    while (length != 0) {
        size_t n = length < sizeof(data) ? length : sizeof(data);
        uff_status_t result = addressed(port, 0x03, offset, NULL, 0, data, n);
        if (result != UFF_OK) {
            return result;
        }
        for (size_t i = 0; i < n; ++i) {
            uint8_t want = expected != NULL ? expected[i] : 0xff;
            if (before_program) {
                if ((data[i] & want) != want) {
                    return UFF_ERR_PROGRAM;
                }
            } else if (data[i] != want) {
                return UFF_ERR_PROGRAM;
            }
        }
        if (expected != NULL) {
            expected += n;
        }
        offset += n;
        length -= n;
    }
    return UFF_OK;
}

static uff_status_t mutate(const uff_spi_nor_t* port, uint8_t opcode,
                           uint64_t offset, const uint8_t* bytes, size_t n) {
    uff_status_t result = enable(port);
    if (result == UFF_OK) {
        result = addressed(port, opcode, offset, bytes, n, NULL, 0);
    }
    if (result == UFF_OK) {
        result = ready(port);
    }
    if (result == UFF_OK) {
        uint8_t flags;
        result = status(port, &flags);
        if (result == UFF_OK && (flags & 2u) != 0) {
            result = UFF_ERR_ACCESS;
        }
    }
    /* An ignored, protected command can leave WEL set. Clear it after
     * successful completion, and make a best effort on a bus error.
     */
    const uint8_t disable = 0x04;
    uff_status_t cleared = transfer(port, &disable, 1, NULL, 0, NULL, 0);
    return result == UFF_OK ? cleared : result;
}

static uff_status_t program_bytes(void* context, uint64_t offset,
                                  const void* buf, size_t length) {
    uff_spi_nor_t* port = context;
    const uint8_t* bytes = buf;
    if (!contains(offset, length)) {
        return UFF_ERR_RANGE;
    }
    uff_status_t result = ready(port);
    if (result == UFF_OK) {
        result = check_bytes(port, offset, bytes, length, true);
    }
    while (result == UFF_OK && length != 0) {
        size_t n = NOR_PAGE - (size_t)(offset % NOR_PAGE);
        if (n > length) {
            n = length;
        }
        result = mutate(port, 0x02, offset, bytes, n);
        if (result == UFF_OK) {
            result = check_bytes(port, offset, bytes, n, false);
        }
        bytes += n;
        offset += n;
        length -= n;
    }
    return result;
}

static uff_status_t erase_sectors(void* context, uint64_t offset,
                                  uint64_t length) {
    uff_spi_nor_t* port = context;
    if (!contains(offset, length)) {
        return UFF_ERR_RANGE;
    }
    if (offset % NOR_SECTOR || length % NOR_SECTOR) {
        return UFF_ERR_ALIGNMENT;
    }
    uff_status_t result = ready(port);
    while (result == UFF_OK && length != 0) {
        result = mutate(port, 0x20, offset, NULL, 0);
        if (result == UFF_OK) {
            result = check_bytes(port, offset, NULL, NOR_SECTOR, false);
        }
        offset += NOR_SECTOR;
        length -= NOR_SECTOR;
    }
    return result;
}

static uff_status_t sync(void* context) {
    return ready(context);
}

static uff_status_t sector(void* context, uint64_t offset, uff_sector_t* out) {
    (void)context;
    if (offset >= NOR_CAPACITY) {
        return UFF_ERR_RANGE;
    }
    out->offset = offset - offset % NOR_SECTOR;
    out->size = NOR_SECTOR;
    return UFF_OK;
}

uff_status_t uff_spi_nor_open(uff_spi_nor_t* port, const uff_spi_bus_t* bus,
                              uint32_t timeout_ms) {
    static const uff_storage_ops_t ops = {read_bytes, program_bytes,
                                          erase_sectors, sync, sector};
    if (port == NULL || bus == NULL || bus->transfer == NULL ||
        bus->time_ms == NULL || timeout_ms == 0 || timeout_ms > INT32_MAX) {
        return UFF_ERR_ARGUMENT;
    }
    uff_spi_nor_t candidate = {.bus = bus, .timeout_ms = timeout_ms};
    uff_status_t result = ready(&candidate);
    if (result != UFF_OK) {
        return result;
    }
    const uint8_t identify = 0x9f;
    const uint8_t expected[] = {0xef, 0x40, 0x17};
    uint8_t id[sizeof(expected)];
    result = transfer(&candidate, &identify, 1, NULL, 0, id, sizeof(id));
    if (result != UFF_OK) {
        return result;
    }
    if (memcmp(id, expected, sizeof(id)) != 0) {
        return UFF_ERR_UNSUPPORTED;
    }
    candidate.device.ops = &ops;
    candidate.device.context = port;
    candidate.device.info = (uff_storage_info_t){
        .capacity = NOR_CAPACITY, .program_unit = 1, .erased_value = 0xff};
    *port = candidate;
    return UFF_OK;
}
