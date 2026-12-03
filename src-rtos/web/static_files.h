#ifndef WEB_STATIC_FILES_H
#define WEB_STATIC_FILES_H

#include <cstddef>
#include <cstring>

/**
 * @brief Content types for files the site serves. Used by the site applet.
 */
namespace static_files {

/** @brief True when @p name ends with ".gz". */
inline bool has_gz_suffix(const char* name) noexcept
{
    const size_t n = std::strlen(name);
    return n > 3 && std::strcmp(name + n - 3, ".gz") == 0;
}

/**
 * @brief Content-Type for a file name. A trailing ".gz" does not count: the type is
 *        that of the content, which the client receives decompressed.
 */
inline const char* content_type_for(const char* name) noexcept
{
    struct Entry {
        const char* ext;
        const char* type;
    };
    static constexpr Entry kTypes[] = {
        {"html", "text/html; charset=utf-8"},
        {"htm",  "text/html; charset=utf-8"},
        {"css",  "text/css; charset=utf-8"},
        {"js",   "text/javascript; charset=utf-8"},
        {"json", "application/json"},
        {"txt",  "text/plain; charset=utf-8"},
        {"jpg",  "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"png",  "image/png"},
        {"gif",  "image/gif"},
        {"svg",  "image/svg+xml"},
        {"ico",  "image/x-icon"},
    };

    size_t n = std::strlen(name);
    if (has_gz_suffix(name))
        n -= 3;

    // The extension is what follows the last '.' of the last segment.
    const char* dot = nullptr;
    for (size_t i = 0; i < n; ++i) {
        if (name[i] == '/')
            dot = nullptr;
        else if (name[i] == '.')
            dot = name + i;
    }
    if (dot) {
        const size_t elen = static_cast<size_t>(name + n - (dot + 1));
        for (const Entry& e : kTypes) {
            if (std::strlen(e.ext) == elen && std::strncmp(dot + 1, e.ext, elen) == 0)
                return e.type;
        }
    }
    return "application/octet-stream";
}

} // namespace static_files

#endif // WEB_STATIC_FILES_H
