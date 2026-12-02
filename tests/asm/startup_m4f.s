    .syntax unified
    .cpu cortex-m4
    .fpu fpv4-sp-d16
    .thumb

    .section .isr_vector, "a", %progbits
    .global g_vectors
g_vectors:
    .word _estack
    .word Reset_Handler
    .word Default_Handler
    .word HardFault_Handler
    .word Default_Handler
    .word Default_Handler
    .word Default_Handler

    .section .text.Reset_Handler
    .global Reset_Handler
    .type Reset_Handler, %function
Reset_Handler:
    /* Enable FPU: CPACR (0xE000ED88) |= (0xF << 20) */
    ldr r0, =0xE000ED88
    ldr r1, [r0]
    orr r1, r1, #(0xF << 20)
    str r1, [r0]
    dsb
    isb

    /* Copy .data */
    ldr r0, =_sdata
    ldr r1, =_edata
    ldr r2, =_sidata
1:
    cmp r0, r1
    itt lt
    ldrlt r3, [r2], #4
    strlt r3, [r0], #4
    blt 1b

    /* Copy .ramfunc */
    ldr r0, =_sramfunc
    ldr r1, =_eramfunc
    ldr r2, =_siramfunc
2:
    cmp r0, r1
    itt lt
    ldrlt r3, [r2], #4
    strlt r3, [r0], #4
    blt 2b

    /* Zero .bss */
    ldr r0, =_sbss
    ldr r1, =_ebss
    movs r2, #0
3:
    cmp r0, r1
    it lt
    strlt r2, [r0], #4
    blt 3b

    bl main

4:
    wfi
    b 4b

    .section .text.Default_Handler
Default_Handler:
HardFault_Handler:
    b .
