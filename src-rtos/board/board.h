#ifndef BOARD_H_INCLUDED
#define BOARD_H_INCLUDED

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Clocks, the indicator lines (PD12..PD15 plus D2 on PA1) and USART2
 * (115200 8N1) for the RTOS target. */
void board_init(void);

void uart_putc(char c);
void uart_write(const char *data, size_t len);

/* No delay_ms()/led_toggle(): SysTick belongs to scmRTOS, and the indicator
 * lines are driven by LedService objects. The bare-metal demo keeps those
 * helpers in src-bare/board.*. */

#ifdef __cplusplus
}
#endif

#endif
