/**
 * \file            stm32_system.c
 * \brief           Configure HSI USART2, B1 and the watchdog.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "stm32_port.h"

#define REG32(a) (*(volatile uint32_t*)(uintptr_t)(a))
#define REG16(a) (*(volatile const uint16_t*)(uintptr_t)(a))
#define USART2 0x40004400u
#define UART_SR REG32(USART2 + 0u)
#define UART_DR REG32(USART2 + 4u)
#define UART_CR1 REG32(USART2 + 12u)
#define IWDG 0x40003000u
#if UFF_BOARD_F1
#define RCC 0x40021000u
#define GPIOA 0x40010800u
#define GPIOC 0x40011000u
#define APB1ENR REG32(RCC + 0x1cu)
#define FLASH_KIB 0x1ffff7e0u
#define CORE_PART 0xc23u
#else
#define RCC 0x40023800u
#define GPIOA 0x40020000u
#define APB1ENR REG32(RCC + 0x40u)
#define FLASH_KIB 0x1fff7a22u
#define CORE_PART 0xc24u
#endif

uff_status_t uff_stm32_open(void) {
    uint32_t ipsr, control;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    __asm__ volatile("mrs %0, control" : "=r"(control));
    /* ES096 2.2.2: an F103 normally returns zero for DBGMCU_IDCODE
     * without a probe. The manufacturing fixture checks the exact device. */
    if (ipsr || (control & 3u) ||
        ((REG32(0xe000ed00u) >> 4) & 0xfffu) != CORE_PART ||
        REG16(FLASH_KIB) != UFF_BOARD_FLASH_SIZE / 1024u ||
        (REG32(RCC) & 3u) != 3u) {
        return UFF_ERR_COMPAT;
    }
#if UFF_BOARD_F1
    uint32_t cfgr = REG32(RCC + 4u);
#else
    uint32_t cfgr = REG32(RCC + 8u);
    /* Reset-mode service keeps ART prefetch and both flash caches disabled.
     * Reject an inherited cache context instead of reading stale array data. */
    if (REG32(0x40023c00u) & 0x700u) {
        return UFF_ERR_STATE;
    }
#endif
    if (cfgr & 0xffffu) { /* HSI with AHB/APB prescalers 1 */
        return UFF_ERR_STATE;
    }
    return UFF_OK;
}

bool uff_stm32_maintenance(void) {
#if UFF_BOARD_F1
    REG32(RCC + 0x18u) |= 1u << 4; /* GPIOC clock */
    (void)REG32(RCC + 0x18u);
    REG32(GPIOC + 0x10u) = 1u << 13;
    REG32(GPIOC + 4u) = (REG32(GPIOC + 4u) & ~(15u << 20)) | (8u << 20);
    /* MB1136 B1, SB17 fitted. The pull-up keeps a disconnected route idle. */
    for (uint32_t i = 0; i < UFF_BOARD_HSI / 1000u; ++i) {
        if (REG32(GPIOC + 8u) & (1u << 13)) {
            return false;
        }
    }
#else
    REG32(RCC + 0x30u) |= 1u;
    (void)REG32(RCC + 0x30u);
    REG32(GPIOA) &= ~3u;
    REG32(GPIOA + 0x0cu) = (REG32(GPIOA + 0x0cu) & ~3u) | 2u;
    /* MB997 B1, SB20 fitted. Reject a transient active sample on reset. */
    for (uint32_t i = 0; i < UFF_BOARD_HSI / 1000u; ++i) {
        if (!(REG32(GPIOA + 0x10u) & 1u)) {
            return false;
        }
    }
#endif
    return true;
}

void uff_stm32_watchdog_feed(void) {
    REG32(IWDG) = 0xaaaau;
}

uff_status_t uff_stm32_watchdog_start(void) {
    REG32(IWDG) = 0xccccu;
    REG32(IWDG) = 0x5555u;
    REG32(IWDG + 4u) = 6u; /* LSI / 256 */
    REG32(IWDG + 8u) = 0xfffu;
    uint32_t remaining = 1000000u;
    while ((REG32(IWDG + 0x0cu) & 3u) && remaining) {
        --remaining;
    }
    if (!remaining) {
        return UFF_ERR_IO;
    }
    uff_stm32_watchdog_feed();
    return UFF_OK;
}

void uff_stm32_uart_open(void) {
#if UFF_BOARD_F1
    REG32(RCC + 0x18u) |= 1u << 2; /* GPIOA */
    (void)REG32(RCC + 0x18u);
    REG32(GPIOA) = (REG32(GPIOA) & ~0xff00u) | 0x4a00u;
#else
    REG32(RCC + 0x30u) |= 1u;
    (void)REG32(RCC + 0x30u);
    REG32(GPIOA + 0x20u) = (REG32(GPIOA + 0x20u) & ~0xff00u) | 0x7700u;
    REG32(GPIOA + 4u) &= ~0xcu;
    REG32(GPIOA + 0x0cu) = (REG32(GPIOA + 0x0cu) & ~0xf0u) | 0x40u;
    REG32(GPIOA) = (REG32(GPIOA) & ~0xf0u) | 0xa0u;
#endif
    APB1ENR |= 1u << 17;
    (void)APB1ENR;
    UART_CR1 = 0u;
    REG32(USART2 + 0x10u) = 0u;
    REG32(USART2 + 0x14u) = 0u;
    REG32(USART2 + 8u) = (UFF_BOARD_HSI + 57600u) / 115200u;
    UART_CR1 = (1u << 13) | (1u << 3) | (1u << 2);
    uff_stm32_ticks_start();
}

void uff_stm32_ticks_start(void) {
    REG32(0xe000e014u) = UFF_BOARD_HSI / 100u - 1u;
    REG32(0xe000e018u) = 0;
    REG32(0xe000e010u) = 5u; /* core clock, no interrupt */
}

bool uff_stm32_tick(void) {
    return (REG32(0xe000e010u) & (1u << 16)) != 0;
}

void uff_stm32_ticks_stop(void) {
    REG32(0xe000e010u) = 0;
    REG32(0xe000e014u) = 0;
    REG32(0xe000e018u) = 0;
}

bool uff_stm32_uart_receive(uint8_t* byte) {
    uint32_t sr = UART_SR;
    if ((sr & 0x2fu) == 0 || !byte) {
        return false;
    }
    uint8_t received = (uint8_t)UART_DR; /* paired SR/DR read clears errors */
    if (sr & 0x0fu) {
        return false;
    }
    *byte = received;
    return true;
}

static bool wait_uart(uint32_t flag) {
    for (unsigned i = 0; i < 100000u; ++i) {
        if (UART_SR & flag) {
            return true;
        }
    }
    return false;
}

uff_status_t uff_stm32_uart_send(const uint8_t* data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (!wait_uart(1u << 7)) {
            return UFF_ERR_IO;
        }
        UART_DR = data[i];
    }
    return wait_uart(1u << 6) ? UFF_OK : UFF_ERR_IO;
}

void uff_stm32_uart_close(void) {
    uff_stm32_ticks_stop();
    UART_CR1 = 0u;
    APB1ENR &= ~(1u << 17);
#if UFF_BOARD_F1
    REG32(GPIOA) = (REG32(GPIOA) & ~0xff00u) | 0x4400u;
#else
    REG32(GPIOA) &= ~0xf0u;
    REG32(GPIOA + 0x0cu) &= ~0xf0u;
    REG32(GPIOA + 0x20u) &= ~0xff00u;
#endif
    __asm__ volatile("dsb" ::: "memory");
}
