//------------------------------------------------------------------------------
/**
 * @file index_page.h
 * @brief The gateway status page as a static FLASH HTML template.
 *
 * Served verbatim at GET /: the SSID, IP and LED state are filled client-side
 * from GET /api/status, so the document needs no per-request formatting.
 */
#ifndef INDEX_PAGE_H
#define INDEX_PAGE_H

namespace index_page {

/// @brief gzip-compressed HTML document (send with Content-Encoding: gzip).
extern const unsigned char data[];

/// @brief Length of data[] in bytes.
extern const unsigned int size;

} // namespace index_page

#endif // INDEX_PAGE_H
