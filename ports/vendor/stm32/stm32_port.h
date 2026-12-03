/**
 * \file            stm32_port.h
 * \brief           Single-owner HSI reference ports for F103RB and F407VG.
 * \author          X-Gen-Lab
 */
#ifndef UFF_STM32_PORT_H
#define UFF_STM32_PORT_H

#include "uff/image.h"

extern const uff_storage_ops_t uff_stm32_flash_ops;
/** Second bounds check at the actual flash controller, selected at link time.
 */
bool uff_stm32_write_allowed(uint64_t offset, uint64_t length, bool erase);
/** Read a signed candidate's vectors from its actual source, including staging.
 */
uff_status_t uff_stm32_validate_image(void* context,
                                      const uff_partition_t* source,
                                      const uff_image_t* verified);
/** Check expected Cortex core, capacity, cold reset clock tree and flash state.
 */
uff_status_t uff_stm32_open(void);
/** Sample the maintained physical service button while in reset context. */
bool uff_stm32_maintenance(void);
/** Start the independent watchdog. The signed APP takes over feeding it. */
uff_status_t uff_stm32_watchdog_start(void);
void uff_stm32_watchdog_feed(void);
void uff_stm32_uart_open(void);
/** A 10 ms polled SysTick at the reference HSI. One owner at a time. */
void uff_stm32_ticks_start(void);
bool uff_stm32_tick(void);
void uff_stm32_ticks_stop(void);
bool uff_stm32_uart_receive(uint8_t* byte);
uff_status_t uff_stm32_uart_send(const uint8_t* data, size_t length);
void uff_stm32_uart_close(void);
#endif
