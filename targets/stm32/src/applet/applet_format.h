#ifndef APPLET_APPLET_FORMAT_H
#define APPLET_APPLET_FORMAT_H

/**
 * @file applet_format.h
 * @brief Checks on a .app image that need no hardware: CRC-32, header and layout.
 *
 * Header-only and free of the RTOS, so the host tests check exactly the code the
 * loader runs on the board.
 */

#include <cstddef>
#include <cstdint>

#include "applet/applet_abi.h"

namespace applet {

/** @brief Why an image was refused. Ok means the check passed. */
enum class Check : uint8_t {
    Ok,
    BadMagic,
    BadAbi,
    BadHeaderSize,
    BadName,
    BadSize,
    TooLarge,
    BadCrc,
    BadInfo,
    BadReloc,
};

/** @brief Short text for a Check, for logs and RPC replies. */
inline const char* check_text(Check c) noexcept
{
    switch (c) {
    case Check::Ok:            return "ok";
    case Check::BadMagic:      return "not an applet image";
    case Check::BadAbi:        return "applet built for another ABI";
    case Check::BadHeaderSize: return "unexpected header size";
    case Check::BadName:       return "bad applet name";
    case Check::BadSize:       return "image size inconsistent";
    case Check::TooLarge:      return "image does not fit applet RAM";
    case Check::BadCrc:        return "CRC mismatch";
    case Check::BadInfo:       return "entry or link table invalid";
    case Check::BadReloc:      return "relocation table invalid";
    }
    return "unknown";
}

/**
 * @brief True for an applet name: 1 to APPLET_NAME_CAP-1 characters of [a-z0-9_].
 * The name is also the file stem: apps/<name>.app.
 */
inline bool valid_applet_name(const char* s) noexcept
{
    if (!s) return false;
    size_t n = 0;
    for (; s[n] != '\0'; ++n) {
        const char c = s[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok || n + 1 >= APPLET_NAME_CAP) return false;
    }
    return n > 0;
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

/** @brief Most relocation entries an image may carry: one per word of the image. */
inline uint32_t max_relocs(uint32_t image_size) noexcept
{
    return image_size / 4u;
}

/**
 * @brief Validate a header before any of the image is read.
 *
 * @param h            Header as read from the file.
 * @param expect_name  Name the file must carry (the applet's name, i.e. its file stem).
 * @param max_mem      Largest block the core can give the image (applet RAM capacity).
 */
inline Check check_header(const AppletHeader& h, const char* expect_name, uint32_t max_mem) noexcept
{
    if (h.magic != APPLET_MAGIC)                       return Check::BadMagic;
    if (h.abi != APPLET_ABI)                           return Check::BadAbi;
    if (h.header_size != sizeof(AppletHeader))         return Check::BadHeaderSize;

    // The name must be NUL-terminated inside the field and equal the expected name.
    size_t i = 0;
    while (i < APPLET_NAME_CAP && h.name[i] != '\0') ++i;
    if (i == APPLET_NAME_CAP || !expect_name) return Check::BadName;
    for (size_t k = 0; k <= i; ++k) {
        if (h.name[k] != expect_name[k]) return Check::BadName;
    }

    // The entry table (AppletInfo) is the first thing in the image.
    constexpr uint32_t kMinImage = 4u * sizeof(uint32_t);
    if (h.image_size < kMinImage)                      return Check::BadSize;
    if (h.mem_size < h.image_size)                     return Check::BadSize;
    if (h.mem_size > max_mem)                          return Check::TooLarge;
    if (h.reloc_count > max_relocs(h.image_size))      return Check::BadReloc;
    return Check::Ok;
}

/**
 * @brief Check that the file holds exactly header + image + relocation table.
 * @param file_size  Bytes of the .app file.
 */
inline Check check_layout(const AppletHeader& h, uint64_t file_size) noexcept
{
    const uint64_t want = sizeof(AppletHeader) + uint64_t{h.image_size} + 4u * uint64_t{h.reloc_count};
    return file_size == want ? Check::Ok : Check::BadSize;
}

/** @brief Compare the computed image CRC with the header's. */
inline Check check_crc(const AppletHeader& h, uint32_t image_crc) noexcept
{
    return image_crc == h.image_crc32 ? Check::Ok : Check::BadCrc;
}

} // namespace applet

#endif // APPLET_APPLET_FORMAT_H
