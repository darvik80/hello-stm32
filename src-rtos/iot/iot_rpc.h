#ifndef IOT_IOT_RPC_H
#define IOT_IOT_RPC_H

#include <cstddef>
#include <cstdint>

#include "etl/string_view.h"
#include "iot/iot_json.h"

namespace cogitor::iot {

class IotClient;

enum class RpcParamType : uint8_t {
    Int,
    Bool,
    String,
};

struct RpcParamDef {
    const char*  name           = nullptr;
    RpcParamType type           = RpcParamType::Int;
    bool         required       = true;
    bool         has_default    = false;
    int64_t      default_int    = 0;
    bool         default_bool   = false;
    const char*  default_string = nullptr;
};

constexpr RpcParamDef rpc_int(const char* name, bool required = true) noexcept
{
    return {name, RpcParamType::Int, required, false, 0, false, nullptr};
}
constexpr RpcParamDef rpc_int(const char* name, bool required, int64_t def) noexcept
{
    return {name, RpcParamType::Int, required, true, def, false, nullptr};
}
constexpr RpcParamDef rpc_bool(const char* name, bool required = true) noexcept
{
    return {name, RpcParamType::Bool, required, false, 0, false, nullptr};
}
constexpr RpcParamDef rpc_bool(const char* name, bool required, bool def) noexcept
{
    return {name, RpcParamType::Bool, required, true, 0, def, nullptr};
}
constexpr RpcParamDef rpc_str(const char* name, bool required = true) noexcept
{
    return {name, RpcParamType::String, required, false, 0, false, nullptr};
}
constexpr RpcParamDef rpc_str(const char* name, bool required, const char* def) noexcept
{
    return {name, RpcParamType::String, required, true, 0, false, def};
}

constexpr const char* rpc_param_type_name(RpcParamType type) noexcept
{
    switch (type) {
    case RpcParamType::Int:    return "int";
    case RpcParamType::Bool:   return "bool";
    case RpcParamType::String: return "string";
    }
    return "any";
}

/// Built-in discovery method. Returns JSON array of { method, description, params, required }.
constexpr etl::string_view kRpcListMethod = "rpc-list";

/// Zero-allocation view over an RPC `params` JSON object.
class RpcParams {
public:
    explicit constexpr RpcParams(etl::string_view json) noexcept : json_(json) {}

    bool get(etl::string_view key, int& out) const noexcept
    {
        int64_t v = 0;
        if (!json_get_int(json_, key, v)) return false;
        out = static_cast<int>(v);
        return true;
    }

    bool get(etl::string_view key, int64_t& out) const noexcept
    {
        return json_get_int(json_, key, out);
    }

    bool get(etl::string_view key, bool& out) const noexcept
    {
        return json_get_bool(json_, key, out);
    }

    bool get(etl::string_view key, etl::string_view& out) const noexcept
    {
        return json_get_string(json_, key, out);
    }

    int get_int(etl::string_view key, int fallback = 0) const noexcept
    {
        int v = fallback;
        return get(key, v) ? v : fallback;
    }

    bool get_bool(etl::string_view key, bool fallback = false) const noexcept
    {
        bool v = fallback;
        return get(key, v) ? v : fallback;
    }

    etl::string_view get_str(etl::string_view key, etl::string_view fallback = {}) const noexcept
    {
        etl::string_view v;
        return get(key, v) ? v : fallback;
    }

    etl::string_view raw() const noexcept { return json_; }

private:
    etl::string_view json_;
};

/**
 * @brief Fixed-capacity firmware RPC catalog + dispatch.
 *
 * `rpc-list` (and `rpc_list`) is built-in and not stored in the table.
 */
class RpcRegistry {
public:
    static constexpr uint8_t kMaxMethods = 16;

    using Handler = void (*)(IotClient& iot,
                             etl::string_view request_id,
                             const RpcParams& params,
                             void* ctx);

    bool add(const char* method,
             const RpcParamDef* params,
             uint8_t param_count,
             Handler handler,
             void* ctx,
             const char* description = nullptr) noexcept;

    bool add(const char* method,
             Handler handler,
             void* ctx,
             const char* description = nullptr) noexcept
    {
        return add(method, nullptr, 0, handler, ctx, description);
    }

    template <size_t N>
    bool add(const char* method,
             const RpcParamDef (&params)[N],
             Handler handler,
             void* ctx,
             const char* description = nullptr) noexcept
    {
        static_assert(N <= 255, "too many RPC params");
        return add(method, params, static_cast<uint8_t>(N), handler, ctx, description);
    }

    /// Handle `rpc-list` or a registered method. Returns false -> caller should 404.
    bool dispatch(IotClient& iot,
                  etl::string_view request_id,
                  etl::string_view method,
                  etl::string_view params_json) const;

    /// Format the `rpc-list` JSON array into @p buf. Returns false on overflow.
    bool write_list_json(char* buf, size_t cap, size_t& out_len) const noexcept;

    uint8_t count() const noexcept { return count_; }

private:
    struct Entry {
        const char*        method      = nullptr;
        const char*        description = nullptr;
        const RpcParamDef* params      = nullptr;
        uint8_t            param_count = 0;
        Handler            handler     = nullptr;
        void*              ctx         = nullptr;
    };

    const Entry* find(etl::string_view method) const noexcept;

    Entry   methods_[kMaxMethods]{};
    uint8_t count_ = 0;
};

} // namespace cogitor::iot

#endif // IOT_IOT_RPC_H
