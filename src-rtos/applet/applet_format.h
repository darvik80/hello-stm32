#ifndef APPLET_APPLET_FORMAT_H
#define APPLET_APPLET_FORMAT_H

/**
 * @file applet_format.h
 * @brief Checks on a .app image that need no hardware: CRC-32 and header validation.
 *
 * Header-only and free of the RTOS, so the host tests check exactly the code the
 * loader runs on the board.
 */

#include <cstddef>
#include <cstdint>

#include "applet/applet_abi.h"

namespace applet {

/** @brief Why an image was refused. Ok means the header is acceptable. */
enum class Check : uint8_t {
    Ok,
    BadMagic,
    BadAbi,
    BadHeaderSize,
    BadLoadAddr,
    BadName,
    BadSize,
    TooLarge,
    BadCrc,
    BadInfo,
};

/** @brief Short text for a Check, for logs and RPC replies. */
inline const char* check_text(Check c) noexcept
{
    switch (c) {
    case Check::Ok:            return "ok";
    case Check::BadMagic:      return "not an applet image";
    case Check::BadAbi:        return "applet built for another ABI";
    case Check::BadHeaderSize: return "unexpected header size";
    case Check::BadLoadAddr:   return "image linked for another slot";
    case Check::BadName:       return "applet name mismatch";
    case Check::BadSize:       return "image size inconsistent";
    case Check::TooLarge:      return "image does not fit the slot";
    case Check::BadCrc:        return "CRC mismatch";
    case Check::BadInfo:       return "entry table invalid";
    }
    return "unknown";
}

/**
 * @brief Continue a CRC-32 (IEEE 802.3, reflected, as zlib.crc32) over @p n bytes.
 * @param state  Running state; start with 0xFFFFFFFF and finish with ~state.
 */
inline uint32_t crc32_update(uint32_t state, const uint8_t* p, size_t n) noexcept
{
    for (size_t i = 0; i < n; ++i) {
        state ^= p[i];
        for (int k = 0; k < 8; ++k)
            state = (state >> 1) ^ (0xEDB88320u & (0u - (state & 1u)));
    }
    return state;
}

/** @brief CRC-32 of a whole buffer, equal to zlib.crc32() of the same bytes. */
inline uint32_t crc32(const uint8_t* p, size_t n) noexcept
{
    return ~crc32_update(0xFFFFFFFFu, p, n);
}

/**
 * @brief Validate a header against the slot it is about to be loaded into.
 *
 * Checks everything except the image CRC, which needs the bytes (see check_crc()).
 *
 * @param h            Header as read from the file.
 * @param slot_addr    Address of the slot the applet is loaded into.
 * @param slot_size    Capacity of that slot in bytes.
 * @param expect_name  Name the file must carry (the slot's applet name).
 */
inline Check check_header(const AppletHeader& h, uint32_t slot_addr, uint32_t slot_size,
                          const char* expect_name) noexcept
{
    if (h.magic != APPLET_MAGIC)                       return Check::BadMagic;
    if (h.abi != APPLET_ABI)                           return Check::BadAbi;
    if (h.header_size != sizeof(AppletHeader))         return Check::BadHeaderSize;
    if (h.load_addr != slot_addr)                      return Check::BadLoadAddr;

    // The name must be NUL-terminated inside the field and equal the slot's name.
    size_t i = 0;
    while (i < APPLET_NAME_CAP && h.name[i] != '\0') ++i;
    if (i == APPLET_NAME_CAP) return Check::BadName;
    for (size_t k = 0; k <= i; ++k) {
        if (h.name[k] != expect_name[k]) return Check::BadName;
    }

    // The entry table (four words on the target) is the first thing in the image.
    constexpr uint32_t kMinImage = 4u * sizeof(uint32_t);
    if (h.image_size < kMinImage)                     return Check::BadSize;
    if (h.mem_size < h.image_size)                    return Check::BadSize;
    if (h.mem_size > slot_size)                       return Check::TooLarge;
    return Check::Ok;
}

/** @brief Compare the computed image CRC with the header's. */
inline Check check_crc(const AppletHeader& h, uint32_t image_crc) noexcept
{
    return image_crc == h.image_crc32 ? Check::Ok : Check::BadCrc;
}

} // namespace applet

#endif // APPLET_APPLET_FORMAT_H
