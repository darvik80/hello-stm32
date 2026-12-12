#ifndef LWIP_ARCH_CC_H
#define LWIP_ARCH_CC_H

/**
 * @file arch/cc.h
 * @brief Compiler/architecture glue for lwIP on arm-none-eabi (Cortex-M4F).
 *
 * Byte order is little-endian, structures are packed with GCC attributes, and
 * diagnostics go through the two extern "C" shims implemented in lwip_port.cpp.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef uint8_t  u8_t;
typedef int8_t   s8_t;
typedef uint16_t u16_t;
typedef int16_t  s16_t;
typedef uint32_t u32_t;
typedef int32_t  s32_t;
typedef uintptr_t mem_ptr_t;

#define BYTE_ORDER LITTLE_ENDIAN

#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_STRUCT   __attribute__((packed))
#define PACK_STRUCT_END
#define PACK_STRUCT_FIELD(x) x

#define LWIP_PLATFORM_HTONS(x) __builtin_bswap16(x)
#define LWIP_PLATFORM_HTONL(x) __builtin_bswap32(x)
#define LWIP_PLATFORM_NTOHS(x) __builtin_bswap16(x)
#define LWIP_PLATFORM_NTOHL(x) __builtin_bswap32(x)

#ifdef __cplusplus
extern "C" {
#endif

unsigned int lwip_port_rand(void);
void         lwip_port_panic(const char* msg);

#ifdef __cplusplus
}
#endif

#define LWIP_RAND()             lwip_port_rand()
#define LWIP_PLATFORM_ASSERT(x) lwip_port_panic(x)
#define LWIP_PLATFORM_DIAG(x)   do { } while (0)

#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "lu"
#define S32_F "ld"
#define X32_F "lx"
#define SZT_F "zu"

#define LWIP_UNUSED_ARG(x) (void)(x)

#endif
