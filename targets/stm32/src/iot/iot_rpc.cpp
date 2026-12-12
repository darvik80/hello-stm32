#include "iot/iot_rpc.h"
#include "iot/iot_client.h"

namespace cogitor::iot {

namespace {

bool is_rpc_list(etl::string_view method) noexcept
{
    return method == kRpcListMethod || method == etl::string_view("rpc_list");
}

void write_method_entry(JsonWriter& w,
                        etl::string_view method,
                        const char* description,
                        const RpcParamDef* params,
                        uint8_t param_count) noexcept
{
    w.begin_object();
    w.kv_str("method", method);
    if (description && description[0]) {
        w.kv_str("description", etl::string_view(description));
    }

    w.key("params");
    w.begin_object();
    for (uint8_t i = 0; i < param_count; ++i) {
        const RpcParamDef& p = params[i];
        if (!p.name) continue;
        w.key(etl::string_view(p.name));
        w.begin_object();
        w.kv_str("type", etl::string_view(rpc_param_type_name(p.type)));
        w.kv_bool("required", p.required);
        if (p.has_default) {
            switch (p.type) {
            case RpcParamType::Int:
                w.kv_int("default", p.default_int);
                break;
            case RpcParamType::Bool:
                w.kv_bool("default", p.default_bool);
                break;
            case RpcParamType::String:
                w.kv_str("default", p.default_string ? etl::string_view(p.default_string)
                                                     : etl::string_view(""));
                break;
            }
        }
        w.end_object();
    }
    w.end_object();

    w.key("required");
    w.begin_array();
    for (uint8_t i = 0; i < param_count; ++i) {
        const RpcParamDef& p = params[i];
        if (!p.name || !p.required) continue;
        w.value_str(etl::string_view(p.name));
    }
    w.end_array();

    w.end_object();
}

} // namespace

bool RpcRegistry::add(const char* method,
                      const RpcParamDef* params,
                      uint8_t param_count,
                      Handler handler,
                      void* ctx,
                      const char* description) noexcept
{
    if (!method || !method[0] || !handler) return false;
    const etl::string_view mv(method);
    if (is_rpc_list(mv)) return false;
    if (find(mv) != nullptr) return false;
    if (count_ >= kMaxMethods) return false;

    Entry& e      = methods_[count_++];
    e.method      = method;
    e.description = description;
    e.params      = params;
    e.param_count = param_count;
    e.handler     = handler;
    e.ctx         = ctx;
    return true;
}

const RpcRegistry::Entry* RpcRegistry::find(etl::string_view method) const noexcept
{
    for (uint8_t i = 0; i < count_; ++i) {
        if (methods_[i].method && etl::string_view(methods_[i].method) == method) {
            return &methods_[i];
        }
    }
    return nullptr;
}

bool RpcRegistry::write_list_json(char* buf, size_t cap, size_t& out_len) const noexcept
{
    JsonWriter w(buf, cap);
    w.begin_array();
    write_method_entry(w, kRpcListMethod, "List firmware RPC methods", nullptr, 0);
    for (uint8_t i = 0; i < count_; ++i) {
        const Entry& e = methods_[i];
        write_method_entry(w, etl::string_view(e.method), e.description, e.params, e.param_count);
    }
    w.end_array();
    if (!w.ok()) {
        out_len = 0;
        return false;
    }
    out_len = w.size();
    return true;
}

bool RpcRegistry::dispatch(IotClient& iot,
                           etl::string_view request_id,
                           etl::string_view method,
                           etl::string_view params_json) const
{
    if (is_rpc_list(method)) {
        char buf[kIotRpcListMax];
        size_t len = 0;
        if (!write_list_json(buf, sizeof buf, len)) {
            iot.respond_rpc(request_id, 500, "rpc-list overflow");
            return true;
        }
        iot.respond_rpc(request_id, 0, "ok", etl::string_view(buf, len));
        return true;
    }

    const Entry* e = find(method);
    if (!e || !e->handler) return false;

    const RpcParams params(params_json);
    e->handler(iot, request_id, params, e->ctx);
    return true;
}

} // namespace cogitor::iot
