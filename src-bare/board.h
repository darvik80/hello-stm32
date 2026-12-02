#ifndef BOARD_H_INCLUDED
#define BOARD_H_INCLUDED

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Clocks, the indicator lines (PD12..PD15 plus D2 on PA1) and USART2
 * (115200 8N1) all at once. */
void board_init(void);

void uart_putc(char c);
void uart_write(const char *data, size_t len);

void delay_ms(unsigned int ms);

/* Toggles the header lines PD12..PD15; the board's only user LED, D2 on PA1,
 * is not touched here. */
void led_toggle(void);

#ifdef __cplusplus
}
#endif

#endif
