//******************************************************************************
//*
//*     NICKNAME:  scmRTOS
//*     PROCESSOR: ARM Cortex-M4F
//*     TOOLKIT:   ARM GCC
//*     PURPOSE:   Project-level OS configuration for the hello_rtos demo
//*
//*     Adapted from the scmRTOS v5.2.0 GCC STM32F4xx sample projects
//*     (Copyright (c) 2003-2021, scmRTOS Team; MIT License).
//*     https://github.com/scmrtos/scmrtos
//*
//******************************************************************************

#ifndef  scmRTOS_CONFIG_H
#define  scmRTOS_CONFIG_H

#ifndef __ASSEMBLER__

#include <stdint.h>

typedef uint16_t      timeout_t;
typedef uint_fast32_t tick_count_t;

#endif // __ASSEMBLER__

//------------------------------------------------------------------------------
//
//    Number of user processes. This demo declares three (pr0, pr1, pr2).
//    Must be less than 31.
//
#define  scmRTOS_PROCESS_COUNT                  3

//-----------------------------------------------------------------------------
//
//    Nested interrupts enable inside the System Timer ISR (default for
//    Cortex-M). Value 1 means interrupts stay globally enabled in SysTick ISR.
//
#define scmRTOS_SYSTIMER_NEST_INTS_ENABLE   1

//-----------------------------------------------------------------------------
//
//    System tick counter: enables OS::get_tick_count().
//
#define  scmRTOS_SYSTEM_TICKS_ENABLE        1

//-----------------------------------------------------------------------------
//
//    System Timer hook: not needed - the demo's periodic work is driven by
//    OS::sleep() and by the USART3 receive interrupt, not by a SysTick divider.
//
#define  scmRTOS_SYSTIMER_HOOK_ENABLE       0

//-----------------------------------------------------------------------------
//
//    Idle Process hook: we define OS::idle_process_user_hook() to enter WFI
//    (wait-for-interrupt) so the CPU sleeps until the next tick.
//
#define  scmRTOS_IDLE_HOOK_ENABLE           1

//-----------------------------------------------------------------------------
//
//    Idle Process stack size in bytes. (20 * sizeof(stack_item_t)) is the
//    minimum allowed value; 100 words leaves comfortable headroom.
//
#define scmRTOS_IDLE_PROCESS_STACK_SIZE     (100 * sizeof(stack_item_t))

//-----------------------------------------------------------------------------
//
//    Context Switch User Hook: not used by this demo.
//
#define  scmRTOS_CONTEXT_SWITCH_USER_HOOK_ENABLE  0

//-----------------------------------------------------------------------------
//
//    Debug enable: collects per-process stack-usage and wait-object info.
//
#define scmRTOS_DEBUG_ENABLE                1

//-----------------------------------------------------------------------------
//
//    Process restart facility: not used by this demo.
//
#define scmRTOS_PROCESS_RESTART_ENABLE      0

//-----------------------------------------------------------------------------
//
//    PendSVC_ISR optimization: 0 = near (+- 1Mb) call for the context-switch
//    hook (fine for a single-image firmware).
//
#define scmRTOS_CONTEXT_SWITCH_HOOK_IS_FAR     0

//-----------------------------------------------------------------------------
//
//    Allow processes created in the initial suspended state: not used here.
//
#define scmRTOS_SUSPENDED_PROCESS_ENABLE  0

#endif // scmRTOS_CONFIG_H
//-----------------------------------------------------------------------------
