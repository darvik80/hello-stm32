//******************************************************************************
//*
//*     NICKNAME:  scmRTOS
//*     PROCESSOR: ARM Cortex-M4F
//*     TOOLKIT:   ARM GCC
//*     PURPOSE:   Project-level target configuration for the hello_rtos demo
//*
//*     Adapted from the scmRTOS v5.2.0 GCC STM32F4xx sample projects
//*     (Copyright (c) 2003-2021, scmRTOS Team; MIT License).
//*     https://github.com/scmrtos/scmrtos
//*
//******************************************************************************

#ifndef  scmRTOS_TARGET_CFG_H
#define  scmRTOS_TARGET_CFG_H

//------------------------------------------------------------------------------
// 0 (default): the port owns SysTick as the system timer - it initializes and
// starts it, and expects SysTick_Handler in the vector table (provided by the
// port's os_target.cpp, which overrides the weak alias in our startup.c).
#define SCMRTOS_USE_CUSTOM_TIMER 0

//------------------------------------------------------------------------------
// SysTick clock frequency (Hz) and its interrupt rate (Hz).
// SYSCLK is 168 MHz (see board.cpp); 1000 Hz tick = 1 ms system tick.
#define SYSTICKFREQ     168000000UL
#define SYSTICKINTRATE  1000

//------------------------------------------------------------------------------
// Number of priority bits implemented in hardware (STM32F4 uses 4).
#define CORE_PRIORITY_BITS  4

#endif // scmRTOS_TARGET_CFG_H
