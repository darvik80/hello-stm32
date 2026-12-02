/*
 * newlib retarget: printf() writes to USART2 (ST-Link virtual COM port).
 */

#include <sys/stat.h>

#include "board/board.h"

int _write(int file, char *ptr, int len)
{
    (void)file;
    uart_write(ptr, (size_t)len);
    return len;
}

/* Minimal stubs so the C library does not pull in warnings from nosys. */
int _read(int file, char *ptr, int len)
{
    (void)file;
    (void)ptr;
    (void)len;
    return 0;
}

int _close(int file)
{
    (void)file;
    return -1;
}

int _lseek(int file, int ptr, int dir)
{
    (void)file;
    (void)ptr;
    (void)dir;
    return 0;
}

int _fstat(int file, struct stat *st)
{
    (void)file;
    st->st_mode = S_IFCHR;
    return 0;
}

int _isatty(int file)
{
    (void)file;
    return 1;
}
