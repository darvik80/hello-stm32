#ifndef BOARD_H_INCLUDED
#define BOARD_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

/* Place zero-initialized non-DMA static buffers in STM32F4 64 KiB CCMRAM.
 * Never use on DMA targets or executable code (Cortex-M4 CCMRAM is CPU data only). */
#if defined(__arm__)
#define CCMRAM_BSS __attribute__((section(".ccmram")))
#else
#define CCMRAM_BSS
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Clocks, the indicator line (PD12, plus D2 on PA1) and USART2
 * (115200 8N1) for the RTOS target. */
void board_init(void);

void uart_write(const char *data, size_t len);
size_t uart_read(uint8_t *dst, size_t cap);
void uart_set_rx_wake(void (*cb)(void *ctx), void *ctx);

/* Heap layout (retarget.c). The heap grows from heap_start_addr() up to
 * heap_limit_addr(); heap_break_addr() is the current top and heap_peak_addr()
 * the highest top since boot. */
uintptr_t heap_start_addr(void);
uintptr_t heap_break_addr(void);
uintptr_t heap_peak_addr(void);
uintptr_t heap_limit_addr(void);

/* No delay_ms()/led_toggle(): SysTick belongs to scmRTOS, and the indicator
 * lines are driven by LedService objects. The bare-metal demo keeps those
 * helpers in src-bare/board.*. */

#ifdef __cplusplus
}
#endif

#endif
