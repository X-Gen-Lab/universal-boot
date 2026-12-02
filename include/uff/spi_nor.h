/**
 * \file            spi_nor.h
 * \brief           W25Q64JV-IQ/SQ storage port over a synchronous SPI bus.
 * \author          X-Gen-Lab
 */
#ifndef UFF_SPI_NOR_H
#define UFF_SPI_NOR_H

#include "uff/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * \brief           Run one chip-select transaction: command, transmit, receive.
 * \details         The board owns CS, timeouts, bus locking and pin modes.
 *                  It releases CS on every exit and completes each operation
 *                  before returning. time_ms is a monotonic 32-bit tick.
 */
typedef struct {
    uff_status_t (*transfer)(void* context, const uint8_t* command,
                             size_t command_size, const uint8_t* tx,
                             size_t tx_size, uint8_t* rx, size_t rx_size);
    uint32_t (*time_ms)(void* context);
    void (*poll)(void* context);
    void* context;
} uff_spi_bus_t;

/** Caller-owned port. Keep the object and bus alive while the device is used.
 */
typedef struct {
    uff_storage_t device;
    const uff_spi_bus_t* bus;
    uint32_t timeout_ms;
} uff_spi_nor_t;

/**
 * \brief           Probe a 3-byte-address, standard-SPI W25Q64JV-IQ/SQ.
 * \details         Requires a powered, awake device in normal SPI mode and a
 *                  progressing timebase. timeout_ms bounds one busy interval.
 *                  The port checks the JEDEC ID and verifies changed bytes.
 *                  It preserves the product's protection bits. Serialize all
 *                  calls, including calls made after uncertain I/O outcomes.
 */
uff_status_t uff_spi_nor_open(uff_spi_nor_t* port, const uff_spi_bus_t* bus,
                              uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
#endif
