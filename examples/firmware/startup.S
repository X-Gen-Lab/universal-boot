/* Cold reset startup. No C runtime, RAM execution section is part of .data. */
.syntax unified
.thumb
.section .vectors,"a",%progbits
.balign 512
.global uff_vectors
uff_vectors:
    .word _estack
    .word Reset_Handler
    .rept 5
    .word Default_Handler
    .endr
    .rept 4
    .word 0
    .endr
    .word Default_Handler, Default_Handler, 0, Default_Handler, Default_Handler
    .rept UFF_EXTERNAL_IRQS
    .word Default_Handler
    .endr
.section .text.Reset_Handler,"ax",%progbits
.thumb_func
.global Reset_Handler
.type Reset_Handler,%function
Reset_Handler:
    ldr r0, =uff_vectors
    ldr r1, =0xe000ed08
    str r0, [r1]
    dsb
    isb
    ldr r0, =_sidata
    ldr r1, =_sdata
    ldr r2, =_edata
1:  cmp r1, r2
    bcs 2f
    ldr r3, [r0], #4
    str r3, [r1], #4
    b 1b
2:  ldr r0, =_siroot
    ldr r1, =_sroot
    ldr r2, =_eroot
5:  cmp r1, r2
    bcs 6f
    ldr r3, [r0], #4
    str r3, [r1], #4
    b 5b
6:  ldr r1, =_sbss
    ldr r2, =_ebss
    movs r3, #0
3:  cmp r1, r2
    bcs 4f
    str r3, [r1], #4
    b 3b
4:  bl uff_firmware_main
.thumb_func
.global Default_Handler
Default_Handler:
    wfi
    b Default_Handler
