#include <cstdio>

#include "board.h"

int main()
{
    board_init();

    setvbuf(stdout, nullptr, _IONBF, 0);

    std::printf("\r\nHello, world!\r\n");
    std::printf("STM32F407VET6 @ 168 MHz, USART2 @ 115200 8N1\r\n");

    unsigned long tick = 0;
    for (;;)
    {
        std::printf("Hello from STM32F4! tick = %lu\r\n", tick++);
        led_toggle();
        delay_ms(1000);
    }
}
