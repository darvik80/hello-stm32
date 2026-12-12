//------------------------------------------------------------------------------
/**
 * @file not_found_page.h
 * @brief The 404 page as a static FLASH HTML document.
 *
 * Served for every unrouted path; the requested path is filled in
 * client-side, so the document needs no formatting at runtime.
 */
#ifndef NOT_FOUND_PAGE_H
#define NOT_FOUND_PAGE_H

namespace not_found_page {

/// @brief gzip-compressed HTML document (send with Content-Encoding: gzip).
extern const unsigned char data[];

/// @brief Length of data[] in bytes.
extern const unsigned int size;

} // namespace not_found_page

#endif // NOT_FOUND_PAGE_H
