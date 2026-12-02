/**
 * \file            semihost.h
 * \brief           QEMU Cortex-M qualification-only reporting.
 * \author          X-Gen-Lab
 */
#ifndef UFF_TEST_SEMIHOST_H
#define UFF_TEST_SEMIHOST_H
#include <stdint.h>

static inline void uff_test_host(uint32_t op, const void* arg) {
    register uint32_t r0 __asm__("r0") = op;
    register const void* r1 __asm__("r1") = arg;
    __asm__ volatile("bkpt 0xab" : "+r"(r0), "+r"(r1)::"memory");
}
static inline _Noreturn void uff_test_exit(const char* text, uint32_t code) {
    uint32_t reason[] = {0x20026u, code};
    uff_test_host(4, text);
    uff_test_host(0x20, reason);
    for (;;) {
        __asm__ volatile("wfi");
    }
}
#endif
