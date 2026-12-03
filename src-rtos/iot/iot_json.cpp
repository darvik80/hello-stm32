#include "iot/iot_json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "cJSON.h"

namespace cogitor::iot {

//------------------------------------------------------------------------------
// JsonWriter (backed by cJSON)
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

JsonWriter::~JsonWriter() noexcept
{
    if (root_) {
        cJSON_Delete(root_);
        root_ = nullptr;
    }
}

void JsonWriter::attach(cJSON* item, bool push_container) noexcept
{
    if (!ok_ || !item) {
        if (item) cJSON_Delete(item);
        ok_ = false;
        return;
    }

    if (depth_ == 0) {
        if (root_) {
            cJSON_Delete(item);
            ok_ = false;
            return;
        }
        root_ = item;
        if (push_container) {
            stack_[depth_++] = item;
        }
        return;
    }

    cJSON* parent = stack_[depth_ - 1];
    bool added = false;
    if (cJSON_IsObject(parent)) {
        if (!has_key_) {
            cJSON_Delete(item);
            ok_ = false;
            return;
        }
        added    = cJSON_AddItemToObject(parent, key_buf_, item) != 0;
        has_key_ = false;
    } else {
        added = cJSON_AddItemToArray(parent, item) != 0;
    }

    if (!added) {
        cJSON_Delete(item);
        ok_ = false;
        return;
    }

    if (push_container) {
        if (depth_ >= kMaxDepth) {
            ok_ = false;
            return;
        }
        stack_[depth_++] = item;
    }
}

void JsonWriter::close_container() noexcept
{
    if (!ok_ || depth_ == 0) {
        ok_ = false;
        return;
    }
    --depth_;
    has_key_ = false;

    if (depth_ == 0 && root_) {
        // cJSON_PrintPreallocated requires room for NUL + small safety margin.
        if (cJSON_PrintPreallocated(root_, buf_, static_cast<int>(cap_), 0) != 0) {
            len_ = std::strlen(buf_);
        } else {
            ok_     = false;
            len_    = 0;
            buf_[0] = '\0';
        }
        cJSON_Delete(root_);
        root_ = nullptr;
    }
}

void JsonWriter::begin_object() noexcept
{
    attach(cJSON_CreateObject(), true);
}

void JsonWriter::end_object() noexcept
{
    close_container();
}

void JsonWriter::begin_array() noexcept
{
    attach(cJSON_CreateArray(), true);
}

void JsonWriter::end_array() noexcept
{
    close_container();
}

void JsonWriter::key(etl::string_view k) noexcept
{
    if (!ok_) return;
    if (k.size() >= sizeof key_buf_) {
        ok_ = false;
        return;
    }
    if (!k.empty()) std::memcpy(key_buf_, k.data(), k.size());
    key_buf_[k.size()] = '\0';
    has_key_ = true;
}

void JsonWriter::value_str(etl::string_view s) noexcept
{
    if (!ok_) return;
    // cJSON_CreateString expects a NUL-terminated string.
    char* tmp = static_cast<char*>(std::malloc(s.size() + 1u));
    if (!tmp) {
        ok_ = false;
        return;
    }
    if (!s.empty()) std::memcpy(tmp, s.data(), s.size());
    tmp[s.size()] = '\0';
    cJSON* item = cJSON_CreateString(tmp);
    std::free(tmp);
    attach(item, false);
}

void JsonWriter::value_int(int64_t v) noexcept
{
    if (!ok_) return;
    char tmp[24];
    size_t n = 0;
    uint64_t u = 0;
    size_t pos = 0;
    if (v < 0) {
        tmp[pos++] = '-';
        u = static_cast<uint64_t>(-(v + 1)) + 1u;
    } else {
        u = static_cast<uint64_t>(v);
    }
    char digits[20];
    do {
        digits[n++] = static_cast<char>('0' + (u % 10u));
        u /= 10u;
    } while (u != 0);
    while (n > 0) tmp[pos++] = digits[--n];
    tmp[pos] = '\0';
    attach(cJSON_CreateRaw(tmp), false);
}

void JsonWriter::value_bool(bool v) noexcept
{
    attach(cJSON_CreateBool(v ? 1 : 0), false);
}

void JsonWriter::value_null() noexcept
{
    attach(cJSON_CreateNull(), false);
}

void JsonWriter::value_raw(etl::string_view raw_json) noexcept
{
    if (!ok_) return;
    if (raw_json.empty()) {
        attach(cJSON_CreateNull(), false);
        return;
    }
    char* tmp = static_cast<char*>(std::malloc(raw_json.size() + 1u));
    if (!tmp) {
        ok_ = false;
        return;
    }
    std::memcpy(tmp, raw_json.data(), raw_json.size());
    tmp[raw_json.size()] = '\0';
    cJSON* item = cJSON_CreateRaw(tmp);
    std::free(tmp);
    attach(item, false);
}

//------------------------------------------------------------------------------
// JSON reader helpers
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

bool parse_string_slice(etl::string_view s, size_t& i, etl::string_view& inner) noexcept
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

bool skip_value_slice(etl::string_view s, size_t& i) noexcept
{
    skip_ws(s, i);
    if (i >= s.size()) return false;

    const char c = s[i];
    if (c == '"') {
        etl::string_view dummy;
        return parse_string_slice(s, i, dummy);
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
                if (!parse_string_slice(s, i, dummy)) return false;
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

cJSON* parse_object_item(etl::string_view json, etl::string_view key, cJSON*& out_root) noexcept
{
    out_root = nullptr;
    if (json.empty() || key.empty() || key.size() >= 64u) return nullptr;
    out_root = cJSON_ParseWithLength(json.data(), json.size());
    if (!out_root || !cJSON_IsObject(out_root)) {
        if (out_root) cJSON_Delete(out_root);
        out_root = nullptr;
        return nullptr;
    }
    char kbuf[64];
    std::memcpy(kbuf, key.data(), key.size());
    kbuf[key.size()] = '\0';
    return cJSON_GetObjectItemCaseSensitive(out_root, kbuf);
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
        if (i >= json.size() || json[i] == '}') return false;

        etl::string_view k;
        if (!parse_string_slice(json, i, k)) return false;

        skip_ws(json, i);
        if (i >= json.size() || json[i] != ':') return false;
        ++i;

        skip_ws(json, i);
        const size_t val_start = i;
        if (!skip_value_slice(json, i)) return false;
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
    cJSON* root = nullptr;
    const cJSON* item = parse_object_item(json, key, root);
    bool ok = false;
    if (item && cJSON_IsNumber(item)) {
        const double d = item->valuedouble;
        if (std::isfinite(d) && std::trunc(d) == d) {
            out = static_cast<int64_t>(d);
            ok  = true;
        }
    }
    if (root) cJSON_Delete(root);
    return ok;
}

bool json_get_bool(etl::string_view json, etl::string_view key, bool& out) noexcept
{
    cJSON* root = nullptr;
    const cJSON* item = parse_object_item(json, key, root);
    bool ok = false;
    if (item && cJSON_IsBool(item)) {
        out = cJSON_IsTrue(item) != 0;
        ok  = true;
    }
    if (root) cJSON_Delete(root);
    return ok;
}

} // namespace cogitor::iot
