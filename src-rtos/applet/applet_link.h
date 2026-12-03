#ifndef APPLET_APPLET_LINK_H
#define APPLET_APPLET_LINK_H

/**
 * @file applet_link.h
 * @brief Relocation and symbol helpers for applet images. Header-only, no RTOS, so the
 *        host tests check the same code the loader runs on the board.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "applet/applet_abi.h"

namespace applet {

/**
 * @brief True when the @p len bytes at @p addr lie inside the block [base, base+size).
 *
 * A function address carries the Thumb bit. Callers pass the length they read through it
 * (2 bytes for a Thumb entry), so the bit needs no masking here.
 */
inline bool in_block(uintptr_t addr, uintptr_t base, uint32_t size, uint32_t len) noexcept
{
    const uint64_t a   = static_cast<uint64_t>(addr);
    const uint64_t lo  = static_cast<uint64_t>(base);
    const uint64_t hi  = lo + size;
    return a >= lo && a + len <= hi;
}

/** @brief True when the NUL-terminated string at @p p ends inside the block. */
inline bool cstr_in_block(const char* p, uintptr_t base, uint32_t size) noexcept
{
    if (!p) return false;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (!in_block(a, base, size, 1)) return false;
    const uint64_t end = static_cast<uint64_t>(base) + size;
    for (uint64_t q = a; q < end; ++q) {
        if (p[q - a] == '\0') return true;
    }
    return false;
}

/**
 * @brief Add @p base to the word at offset @p off of the image. The offset must be
 * 4-aligned and the word must lie inside the image.
 */
inline bool apply_reloc(uint8_t* image, uint32_t image_size, uint32_t off, uint32_t base) noexcept
{
    if ((off & 3u) != 0 || off > image_size || image_size - off < 4u) return false;
    uint32_t w = 0;
    std::memcpy(&w, image + off, sizeof w);
    w += base;
    std::memcpy(image + off, &w, sizeof w);
    return true;
}

/** @brief Address of the export named @p name, or nullptr when the table has no such entry. */
inline const void* find_export(const AppletExport* table, uint32_t n, const char* name) noexcept
{
    if (!table || !name) return nullptr;
    for (uint32_t i = 0; i < n; ++i) {
        if (table[i].name && std::strcmp(table[i].name, name) == 0) return table[i].addr;
    }
    return nullptr;
}

} // namespace applet

#endif // APPLET_APPLET_LINK_H
