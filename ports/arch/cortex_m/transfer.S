/* Caller is privileged Thread mode after peripheral quiescence and VTOR update. */
.syntax unified
.thumb
.section .text.uff_cortex_m_transfer,"ax",%progbits
.thumb_func
.global uff_cortex_m_transfer
.type uff_cortex_m_transfer,%function
uff_cortex_m_transfer:
    ldr r1, [r0, #4]
    ldr r2, [r0]
    movs r3, #0
    msr control, r3
    isb
    msr msp, r2
    msr basepri, r3
    msr faultmask, r3
    mov lr, r3
    cpsie i
    bx r1
.size uff_cortex_m_transfer, . - uff_cortex_m_transfer
