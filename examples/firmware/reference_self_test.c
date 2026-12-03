/**
 * \file            reference_self_test.c
 * \brief           Qualify the reference APP timebase before confirmation.
 * \author          X-Gen-Lab
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "reference.h"
#include "stm32_port.h"

bool uff_product_self_test(void) {
    /* At the supported 8/16 MHz HSI a 10 ms period fits this poll budget.
     * The trial owns SysTick at this point. An absent tick fails the check. */
    uff_stm32_ticks_start();
    bool passed = false;
    for (unsigned poll = 0; poll < 200000u; ++poll) {
        if (uff_stm32_tick()) {
            passed = true;
            break;
        }
    }
    uff_stm32_ticks_stop();
    return passed;
}
