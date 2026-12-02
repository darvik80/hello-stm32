//------------------------------------------------------------------------------
/**
 * @file not_found_page.h
 * @brief The 404 page as a static FLASH HTML document.
 *
 * Served for every unrouted path: the mascot cat with a cracked board, the
 * requested path filled in client-side, and links back into the gateway.
 */
#ifndef NOT_FOUND_PAGE_H
#define NOT_FOUND_PAGE_H

namespace not_found_page {

/// @brief The HTML document, NUL-terminated.
extern const char data[];

/// @brief Length of data[] in bytes, excluding the NUL.
extern const unsigned int size;

} // namespace not_found_page

#endif // NOT_FOUND_PAGE_H
