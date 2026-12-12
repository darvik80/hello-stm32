#ifndef IOT_IOT_JSON_H
#define IOT_IOT_JSON_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"

struct cJSON;

namespace cogitor::iot {

/**
 * @brief Bounded JSON writer backed by cJSON.
 *
 * Builds a cJSON tree and renders it unformatted into the caller-supplied buffer
 * when the root object/array closes. Any allocation or buffer overflow sets a
 * sticky error flag (ok() becomes false).
 */
class JsonWriter {
public:
    JsonWriter(char* buf, size_t cap) noexcept;
    ~JsonWriter() noexcept;

    JsonWriter(const JsonWriter&)            = delete;
    JsonWriter& operator=(const JsonWriter&) = delete;

    bool ok() const noexcept { return ok_; }
    size_t size() const noexcept { return len_; }
    etl::string_view view() const noexcept { return etl::string_view(buf_, len_); }

    void begin_object() noexcept;
    void end_object() noexcept;
    void begin_array() noexcept;
    void end_array() noexcept;

    /// Set the key for the next value inside the current object.
    void key(etl::string_view k) noexcept;

    /// Value writers.
    void value_str(etl::string_view s) noexcept;
    void value_int(int64_t v) noexcept;
    void value_bool(bool v) noexcept;
    void value_null() noexcept;
    void value_raw(etl::string_view raw_json) noexcept;

    /// Convenience key + value pairs inside an object.
    void kv_str(etl::string_view k, etl::string_view v) noexcept { key(k); value_str(v); }
    void kv_int(etl::string_view k, int64_t v) noexcept          { key(k); value_int(v); }
    void kv_bool(etl::string_view k, bool v) noexcept            { key(k); value_bool(v); }
    void kv_null(etl::string_view k) noexcept                    { key(k); value_null(); }
    void kv_raw(etl::string_view k, etl::string_view r) noexcept { key(k); value_raw(r); }

private:
    static constexpr uint8_t kMaxDepth = 8;

    void attach(cJSON* item, bool push_container) noexcept;
    void close_container() noexcept;

    char*   buf_;
    size_t  cap_;
    size_t  len_        = 0;
    bool    ok_         = true;
    cJSON*  root_       = nullptr;
    cJSON*  stack_[kMaxDepth]{};
    uint8_t depth_      = 0;
    char    key_buf_[64]{};
    bool    has_key_    = false;
};

/**
 * @brief Find the raw JSON slice for top-level @p key in a JSON object @p json.
 *
 * Returns true and sets @p out_raw to the exact value token (e.g. `"hello"`,
 * `123`, `true`, `{...}`, `[...]`, `null`).
 */
bool json_find_raw(etl::string_view json, etl::string_view key, etl::string_view& out_raw) noexcept;

/**
 * @brief Extract a top-level string value (unquoted view into @p json).
 */
bool json_get_string(etl::string_view json, etl::string_view key, etl::string_view& out) noexcept;

/**
 * @brief Extract a top-level integer value (base-10 signed 64-bit) using cJSON.
 */
bool json_get_int(etl::string_view json, etl::string_view key, int64_t& out) noexcept;

/**
 * @brief Extract a top-level boolean value (`true` or `false`) using cJSON.
 */
bool json_get_bool(etl::string_view json, etl::string_view key, bool& out) noexcept;

} // namespace cogitor::iot

#endif // IOT_IOT_JSON_H
