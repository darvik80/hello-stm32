//------------------------------------------------------------------------------
/**
 * @file cat_image.h
 * @brief The plasticine-cat mascot JPEG, compiled into FLASH and served at GET /cat.
 *
 * Generated from an authored raster image; see cat_image.cpp. Kept as raw JPEG
 * bytes so the pr3 HTTP server can stream it as image/jpeg without any decoder.
 */
#ifndef CAT_IMAGE_H
#define CAT_IMAGE_H

namespace cat_image {

/// @brief Pointer to the JPEG bytes.
extern const unsigned char data[];

/// @brief Length of data[] in bytes.
extern const unsigned int size;

} // namespace cat_image

#endif // CAT_IMAGE_H
