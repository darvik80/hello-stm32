#ifndef WEB_FILE_NAME_H
#define WEB_FILE_NAME_H

#include <cstddef>
#include <cstring>

/**
 * @brief True for a plain relative file name: segments of [A-Za-z0-9._-] separated by
 *        single '/', no empty segment, no "." or "..", no leading or trailing slash.
 *
 * Shared by the upload routes and the static site, so a name that is accepted in
 * one place can never reach storage through the other with a different meaning.
 */
inline bool valid_file_name(const char* p) noexcept
{
    const size_t n = std::strlen(p);
    if (n == 0 || p[0] == '/' || p[n - 1] == '/')
        return false;

    size_t start = 0;
    for (size_t i = 0; i <= n; ++i) {
        const char c = p[i];
        if (c != '/' && c != '\0') {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            if (!ok) return false;
            continue;
        }
        const size_t len = i - start;
        if (len == 0) return false;                                  // "//"
        if (len == 1 && p[start] == '.') return false;               // "."
        if (len == 2 && p[start] == '.' && p[start + 1] == '.') return false;   // ".."
        start = i + 1;
    }
    return true;
}

#endif // WEB_FILE_NAME_H
