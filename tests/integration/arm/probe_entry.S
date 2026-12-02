/* Inspect state installed by the bootloader without repairing VTOR, MSP or masks. */
.syntax unified
.thumb
.section .vectors,"a",%progbits
.balign 512
.word _estack
.word Reset_Handler
.word Fault_Handler, Fault_Handler
.rept 76
.word 0
.endr
.section .text.Reset_Handler,"ax",%progbits
.thumb_func
.global Reset_Handler
.type Reset_Handler,%function
Reset_Handler:
    b uff_firmware_main
.thumb_func
Fault_Handler:
    b Fault_Handler
