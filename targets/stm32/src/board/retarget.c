/*
 * newlib retarget: printf() writes to USART2 (ST-Link virtual COM port).
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

#include "board/board.h"

/*
 * Heap. newlib malloc/free (cJSON, applet images) grow the heap through _sbrk.
 * The default libnosys _sbrk has no upper bound, so a large heap would run into
 * the ISR stack and the painted free area without anyone noticing. This version
 * stops at __heap_end, which ld/STM32F407VE.ld places in front of the ISR area.
 *
 *   _end ........ heap start (bottom of the reserved block)
 *   __heap_end .. heap limit; the ISR stack and free SRAM lie above it
 */
extern char _end[];
extern char __heap_end[];

static char *s_brk;        /* current program break */
static char *s_brk_peak;  /* highest break since boot */

void *_sbrk(ptrdiff_t incr)
{
    char *prev;

    if (s_brk == 0) {
        s_brk = _end;
        s_brk_peak = _end;
    }
    prev = s_brk;

    if (incr > 0 && incr > (ptrdiff_t)(__heap_end - s_brk)) {
        errno = ENOMEM;
        return (void *)-1;
    }
    if (incr < 0 && -incr > (ptrdiff_t)(s_brk - _end)) {
        errno = ENOMEM;
        return (void *)-1;
    }

    s_brk += incr;
    if (s_brk > s_brk_peak) {
        s_brk_peak = s_brk;
    }
    return prev;
}

uintptr_t heap_start_addr(void)
{
    return (uintptr_t)_end;
}

uintptr_t heap_break_addr(void)
{
    return (uintptr_t)(s_brk ? s_brk : _end);
}

uintptr_t heap_peak_addr(void)
{
    return (uintptr_t)(s_brk_peak ? s_brk_peak : _end);
}

uintptr_t heap_limit_addr(void)
{
    return (uintptr_t)__heap_end;
}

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
