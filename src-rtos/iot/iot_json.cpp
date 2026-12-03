#include "iot/iot_json.h"

#include <cstring>

namespace cogitor::iot {

//------------------------------------------------------------------------------
// JsonWriter
//------------------------------------------------------------------------------

JsonWriter::JsonWriter(char* buf, size_t cap) noexcept
    : buf_(buf), cap_(cap)
{
    if (!buf_ || cap_ == 0) {
        ok_ = false;
    } else {
        buf_[0] = '\0';
    }
}

void JsonWriter::put(char c) noexcept
{
    if (!ok_) return;
    if (len_ + 1 >= cap_) { // leave room for '\0'
        ok_ = false;
        return;
    }
    buf_[len_++] = c;
    buf_[len_]   = '\0';
}

void JsonWriter::put_raw(etl::string_view s) noexcept
{
    if (!ok_) return;
    if (len_ + s.size() >= cap_) {
        ok_ = false;
        return;
    }
    if (!s.empty()) {
        std::memcpy(buf_ + len_, s.data(), s.size());
        len_ += s.size();
    }
    buf_[len_] = '\0';
}

void JsonWriter::put_escaped(etl::string_view s) noexcept
{
    put('"');
    for (char c : s) {
        switch (c) {
        case '"':  put_raw("\\\""); break;
        case '\\': put_raw("\\\\"); break;
        case '\n': put_raw("\\n");  break;
        case '\r': put_raw("\\r");  break;
        case '\t': put_raw("\\t");  break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                // Control chars: \u00XX
                static constexpr char kHex[] = "0123456789abcdef";
                const unsigned char u = static_cast<unsigned char>(c);
                char esc[6] = {'\\', 'u', '0', '0', kHex[u >> 4], kHex[u & 0x0F]};
                put_raw(etl::string_view(esc, 6));
            } else {
                put(c);
            }
            break;
        }
    }
    put('"');
}

void JsonWriter::before_value() noexcept
{
    if (after_key_) {
        after_key_ = false;
    } else if (need_comma_) {
        put(',');
    }
}

void JsonWriter::begin_object() noexcept
{
    before_value();
    put('{');
    need_comma_ = false;
}

void JsonWriter::end_object() noexcept
{
    put('}');
    need_comma_ = true;
    after_key_  = false;
}

void JsonWriter::begin_array() noexcept
{
    before_value();
    put('[');
    need_comma_ = false;
}

void JsonWriter::end_array() noexcept
{
    put(']');
    need_comma_ = true;
    after_key_  = false;
}

void JsonWriter::key(etl::string_view k) noexcept
{
    if (need_comma_) put(',');
    put_escaped(k);
    put(':');
    need_comma_ = false;
    after_key_  = true;
}

void JsonWriter::value_str(etl::string_view s) noexcept
{
    before_value();
    put_escaped(s);
    need_comma_ = true;
}

void JsonWriter::value_int(int64_t v) noexcept
{
    before_value();
    char tmp[24];
    size_t n = 0;
    uint64_t u = 0;
    if (v < 0) {
        put('-');
        u = static_cast<uint64_t>(-(v + 1)) + 1u;
    } else {
        u = static_cast<uint64_t>(v);
    }
    do {
        tmp[n++] = static_cast<char>('0' + (u % 10u));
        u /= 10u;
    } while (u != 0);
    while (n > 0) put(tmp[--n]);
    need_comma_ = true;
}

void JsonWriter::value_bool(bool v) noexcept
{
    before_value();
    put_raw(v ? "true" : "false");
    need_comma_ = true;
}

void JsonWriter::value_null() noexcept
{
    before_value();
    put_raw("null");
    need_comma_ = true;
}

void JsonWriter::value_raw(etl::string_view raw_json) noexcept
{
    before_value();
    put_raw(raw_json.empty() ? etl::string_view("null") : raw_json);
    need_comma_ = true;
}

//------------------------------------------------------------------------------
// Flat JSON reader
//------------------------------------------------------------------------------

namespace {

void skip_ws(etl::string_view s, size_t& i) noexcept
{
    while (i < s.size()) {
        const char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
        } else {
            break;
        }
    }
}

/// Parse a JSON string starting at s[i] == '"'. Advances i past the closing '"'.
/// Sets @p inner to the slice between the quotes.
bool parse_string(etl::string_view s, size_t& i, etl::string_view& inner) noexcept
{
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    const size_t start = i;
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '\\') {
            if (i >= s.size()) return false;
            ++i;
        } else if (c == '"') {
            inner = s.substr(start, (i - 1) - start);
            return true;
        }
    }
    return false;
}

/// Skip one JSON value starting at s[i]. Advances i past the value.
bool skip_value(etl::string_view s, size_t& i) noexcept
{
    skip_ws(s, i);
    if (i >= s.size()) return false;

    const char c = s[i];
    if (c == '"') {
        etl::string_view dummy;
        return parse_string(s, i, dummy);
    }
    if (c == '{' || c == '[') {
        const char open  = c;
        const char close = (c == '{') ? '}' : ']';
        int depth = 1;
        ++i;
        while (i < s.size() && depth > 0) {
            const char ch = s[i];
            if (ch == '"') {
                etl::string_view dummy;
                if (!parse_string(s, i, dummy)) return false;
            } else if (ch == open) {
                ++depth;
                ++i;
            } else if (ch == close) {
                --depth;
                ++i;
            } else {
                ++i;
            }
        }
        return depth == 0;
    }

    // Primitive: number, true, false, null.
    const size_t start = i;
    while (i < s.size()) {
        const char ch = s[i];
        if (ch == ',' || ch == '}' || ch == ']' ||
            ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            break;
        }
        ++i;
    }
    return i > start;
}

} // namespace

bool json_find_raw(etl::string_view json, etl::string_view key, etl::string_view& out_raw) noexcept
{
    size_t i = 0;
    skip_ws(json, i);
    if (i >= json.size() || json[i] != '{') return false;
    ++i;

    for (;;) {
        skip_ws(json, i);
        if (i >= json.size()) return false;
        if (json[i] == '}') return false;

        etl::string_view k;
        if (!parse_string(json, i, k)) return false;

        skip_ws(json, i);
        if (i >= json.size() || json[i] != ':') return false;
        ++i;

        skip_ws(json, i);
        const size_t val_start = i;
        if (!skip_value(json, i)) return false;
        const size_t val_end = i;

        if (k == key) {
            out_raw = json.substr(val_start, val_end - val_start);
            return true;
        }

        skip_ws(json, i);
        if (i >= json.size()) return false;
        if (json[i] == ',') {
            ++i;
            continue;
        }
        if (json[i] == '}') return false;
        return false;
    }
}

bool json_get_string(etl::string_view json, etl::string_view key, etl::string_view& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw)) return false;
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    out = raw.substr(1, raw.size() - 2);
    return true;
}

bool json_get_int(etl::string_view json, etl::string_view key, int64_t& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw) || raw.empty()) return false;

    size_t i = 0;
    bool neg = false;
    if (raw[i] == '-') {
        neg = true;
        ++i;
    }
    if (i >= raw.size()) return false;

    uint64_t acc = 0;
    while (i < raw.size()) {
        const char c = raw[i];
        if (c < '0' || c > '9') return false;
        acc = acc * 10u + static_cast<uint64_t>(c - '0');
        ++i;
    }
    out = neg ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
    return true;
}

bool json_get_bool(etl::string_view json, etl::string_view key, bool& out) noexcept
{
    etl::string_view raw;
    if (!json_find_raw(json, key, raw)) return false;
    if (raw == "true")  { out = true;  return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

} // namespace cogitor::iot
