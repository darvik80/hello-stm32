//******************************************************************************
//  Minimal Cortex-M4F PendSV context switch (lazy FPU stacking).
//  Adapted from the MIT-licensed scmRTOS Cortex-M4F GCC port
//  (Copyright (c) 2012-2021 Anton B. Gusev / scmRTOS Team).
//******************************************************************************

    .syntax unified
    .cpu cortex-m4
    .fpu fpv4-sp-d16
    .thumb
    .text
    .align 2

    .extern rtos_context_switch
    .global PendSV_Handler
    .global rtos_start_first

//------------------------------------------------------------------------------
// PendSV_Handler: save current thread (PSP), call rtos_context_switch(sp),
// restore next thread (returned in R0).
//------------------------------------------------------------------------------
.thumb_func
PendSV_Handler:
    CPSID     I
    MRS       R0, PSP
    TST       LR, #0x10          // EXC_RETURN[4] == 0 -> FPU context active
    IT        EQ
    VSTMDBEQ  R0!, {S16-S31}
    STMDB     R0!, {R4-R11, LR}

    LDR       R1, =rtos_context_switch
    BLX       R1                 // R0 = next_sp

    LDMIA     R0!, {R4-R11, LR}
    TST       LR, #0x10
    IT        EQ
    VLDMIAEQ  R0!, {S16-S31}
    MSR       PSP, R0
    CPSIE     I
    BX        LR

//------------------------------------------------------------------------------
// void rtos_start_first(uint32_t* stack_top, void (*trampoline)(void*, void*),
//                       void* fn, void* arg)
// Switches Thread mode to PSP at stack_top, enables IRQs, and jumps to trampoline(fn, arg).
//------------------------------------------------------------------------------
.thumb_func
rtos_start_first:
    MSR       PSP, R0            // R0 = stack_top (8-byte aligned)
    MOV       R0, #2             // CONTROL.SPSEL = 1 (use PSP in Thread mode)
    MSR       CONTROL, R0
    ISB
    MOV       R0, R2             // arg0 = fn
    MOV       R2, R1             // save trampoline
    MOV       R1, R3             // arg1 = arg
    CPSIE     I
    BX        R2                 // trampoline(fn, arg) — never returns

    .end
