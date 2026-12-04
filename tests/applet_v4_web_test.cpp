#include "doctest.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "kernel/event_loop.h"
#include "kernel/module_loader.h"
#include "kernel/net_mux.h"

extern const AppletModule kHostHttpModule;
extern const AppletModule kHostSiteModule;
extern const AppletModule kHostStoreModule;

namespace {

class FakeNetDriver final : public kernel::NetDriver {
public:
    bool        up       = true;
    std::string ip_addr  = "192.168.1.21";
    uint32_t    speed    = 460800;
    uint16_t    srv_port = 0;

    std::map<uint8_t, std::string> tx;
    std::vector<uint8_t>           closed;

    bool        is_up() const noexcept override { return up; }
    const char* ip() const noexcept override { return ip_addr.c_str(); }
    uint32_t    link_speed() const noexcept override { return speed; }
    uint8_t     max_sockets() const noexcept override { return 5; }

    bool    start_server(uint16_t port) noexcept override { srv_port = port; return true; }
    void    stop_server() noexcept override { srv_port = 0; }
    bool    open_client(uint8_t, KernelSockProto, const char*, uint16_t) noexcept override { return true; }
    int32_t send(uint8_t id, const uint8_t* data, uint32_t len) noexcept override
    {
        tx[id].append(reinterpret_cast<const char*>(data), len);
        return static_cast<int32_t>(len);
    }
    void close(uint8_t id) noexcept override { closed.push_back(id); }
};

struct WebRig {
    kernel::EventLoop    loop;
    FakeNetDriver        drv;
    kernel::NetMux       mux;
    kernel::ModuleLoader loader;

    KernelLoopApi   loop_api{};
    KernelLogApi    log_api{};
    KernelHwApi     hw_api{};
    KernelConfigApi cfg_api{};
    KernelFsApi     fs_api{};
    KernelNetApi    net_api{};
    KernelAppletApi app_api{};
    KernelApi       kapi{};

    bool led_on = false;
    std::string token = "secret-token";
    std::vector<std::string> logs;

    std::map<std::string, std::string> flash_files;
    std::string read_buf;
    bool        reading = false;
    std::string write_name;
    std::string write_buf;
    bool        writing = false;
    int         formats = 0;

    static WebRig* s;

    WebRig()
        : mux(&drv)
    {
        s = this;

        loop_api.timer_add    = [](uint32_t d, int r, KernelCallback cb, void* ctx) { return s->loop.timer_add(d, r != 0, cb, ctx); };
        loop_api.timer_cancel = [](KernelTimerId id) { s->loop.timer_cancel(id); };
        loop_api.post         = [](KernelCallback cb, void* ctx) { return s->loop.post(cb, ctx) ? 1 : 0; };
        loop_api.on_event     = [](KernelEvent e, KernelEventFn cb, void* ctx) { return s->loop.on_event(e, cb, ctx); };
        loop_api.off_event    = [](KernelEventSubId id) { s->loop.off_event(id); };

        log_api.write = [](KernelLogLevel, const char* tag, const char* msg) {
            s->logs.push_back(std::string(tag) + ": " + msg);
        };

        hw_api.led_get = [](uint8_t) -> int { return s->led_on ? 1 : 0; };
        hw_api.led_set = [](uint8_t, int on) { s->led_on = (on != 0); };

        cfg_api.wifi_ssid    = []() -> const char* { return "LabWiFi"; };
        cfg_api.upload_token = []() -> const char* { return s->token.c_str(); };

        fs_api.open_read = [](KernelVolume, const char* path, uint32_t* size) -> int {
            auto it = s->flash_files.find(path);
            if (it == s->flash_files.end()) return 0;
            s->read_buf = it->second;
            s->reading  = true;
            *size = static_cast<uint32_t>(s->read_buf.size());
            return 1;
        };
        fs_api.read_at = [](KernelVolume, uint32_t off, uint8_t* dst, uint32_t cap) -> int {
            if (!s->reading || off >= s->read_buf.size()) return 0;
            const uint32_t rem = static_cast<uint32_t>(s->read_buf.size() - off);
            const uint32_t n   = rem < cap ? rem : cap;
            std::memcpy(dst, s->read_buf.data() + off, n);
            return static_cast<int>(n);
        };
        fs_api.close_read = [](KernelVolume) { s->reading = false; };

        fs_api.write_begin = [](KernelVolume, const char* path) -> int {
            if (s->writing) return 0;
            s->writing    = true;
            s->write_name = path;
            s->write_buf.clear();
            return 1;
        };
        fs_api.write_chunk = [](KernelVolume, const uint8_t* d, uint32_t n) -> int {
            if (!s->writing) return 0;
            s->write_buf.append(reinterpret_cast<const char*>(d), n);
            return 1;
        };
        fs_api.write_end = [](KernelVolume) -> int {
            if (!s->writing) return 0;
            s->flash_files[s->write_name] = s->write_buf;
            s->writing = false;
            return 1;
        };
        fs_api.write_abort = [](KernelVolume) { s->writing = false; s->write_buf.clear(); };
        fs_api.format      = [](KernelVolume) -> int { s->flash_files.clear(); ++s->formats; return 1; };

        kernel::NetMux::bind_api(&mux, net_api);

        app_api.load         = [](const char* n, char* e, uint32_t c) { return s->loader.load(n, e, c) ? 1 : 0; };
        app_api.unload       = [](const char* n, char* e, uint32_t c) { return s->loader.unload(n, e, c) ? 1 : 0; };
        app_api.state        = [](const char* n) { return s->loader.state(n); };
        app_api.get_function = [](const char* a, const char* f) { return s->loader.get_function(a, f); };
        app_api.count        = []() { return s->loader.count(); };
        app_api.info         = [](uint32_t i, KernelAppletStatus* o) { return s->loader.info(i, o) ? 1 : 0; };

        kapi.abi    = KERNEL_ABI;
        kapi.loop   = &loop_api;
        kapi.log    = &log_api;
        kapi.hw     = &hw_api;
        kapi.config = &cfg_api;
        kapi.fs     = &fs_api;
        kapi.net    = &net_api;
        kapi.applet = &app_api;

        kernel::ModuleLoader::Config cfg{};
        cfg.kernel_api = &kapi;
        cfg.loop       = &loop;
        cfg.native_fn  = [](const char* name, void*) -> const AppletModule* {
            if (std::strcmp(name, "http") == 0)  return &kHostHttpModule;
            if (std::strcmp(name, "site") == 0)  return &kHostSiteModule;
            if (std::strcmp(name, "store") == 0) return &kHostStoreModule;
            return nullptr;
        };
        loader.configure(cfg);
    }

    ~WebRig()
    {
        loader.unload_all();
    }

    std::string send_http(uint8_t conn, const std::string& raw, bool byte_by_byte = false)
    {
        drv.tx[conn].clear();
        mux.on_driver_accept(conn);
        if (byte_by_byte) {
            for (char ch : raw) {
                const uint8_t b = static_cast<uint8_t>(ch);
                mux.on_driver_recv(conn, &b, 1);
            }
        } else {
            mux.on_driver_recv(conn, reinterpret_cast<const uint8_t*>(raw.data()),
                               static_cast<uint32_t>(raw.size()));
        }
        return drv.tx[conn];
    }
};

WebRig* WebRig::s = nullptr;

} // namespace

TEST_SUITE("applet_v4_web") {

TEST_CASE("http + site + store load via DLL deps and serve dynamic, static, PUT and 404")
{
    WebRig rig;
    char err[64] = "";

    // Loading site and store automatically loads http once.
    REQUIRE(rig.loader.load("site", err, sizeof err));
    REQUIRE(rig.loader.load("store", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.drv.srv_port == 80);

    // 1. Dynamic route /api/status
    const std::string status = rig.send_http(0, "GET /api/status HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(status.find("HTTP/1.1 200 OK") == 0);
    CHECK(status.find("\"ssid\":\"LabWiFi\"") != std::string::npos);
    CHECK(status.find("\"led\":0") != std::string::npos);

    // 2. Dynamic LED toggle
    const std::string led = rig.send_http(0, "GET /api/led/on HTTP/1.1\r\n\r\n");
    CHECK(led.find("\"led\":1") != std::string::npos);
    CHECK(rig.led_on);

    // 3. PUT without valid token -> 401
    const std::string unauth = rig.send_http(
        1,
        "PUT /flash/site/index.html HTTP/1.1\r\n"
        "X-Upload-Token: wrong\r\n"
        "Content-Length: 5\r\n\r\n"
        "hello");
    CHECK(unauth.find("HTTP/1.1 401 Unauthorized") == 0);
    CHECK(rig.flash_files.empty());

    // 4. PUT with valid token (delivered byte-by-byte!) -> 201 stored
    const std::string put_ok = rig.send_http(
        1,
        "PUT /flash/site/index.html.gz HTTP/1.1\r\n"
        "X-Upload-Token: secret-token\r\n"
        "Content-Length: 11\r\n\r\n"
        "GZIPPEDHTML",
        true);
    CHECK(put_ok.find("HTTP/1.1 201 Created") == 0);
    CHECK(rig.flash_files["site/index.html.gz"] == "GZIPPEDHTML");

    // 5. GET / served by site applet from /flash/site/index.html.gz
    const std::string home = rig.send_http(2, "GET / HTTP/1.1\r\nX-Real-IP: 1.2.3.4\r\n\r\n");
    CHECK(home.find("HTTP/1.1 200 OK") == 0);
    CHECK(home.find("Content-Encoding: gzip") != std::string::npos);
    CHECK(home.find("GZIPPEDHTML") != std::string::npos);

    // 6. Unknown path -> gzip 404 from WebRouter
    const std::string nf = rig.send_http(2, "GET /missing HTTP/1.1\r\n\r\n");
    CHECK(nf.find("HTTP/1.1 404 Not Found") == 0);
    CHECK(nf.find("Content-Encoding: gzip") != std::string::npos);

    // 7. Unloading http while site/store run is refused; unloading site+store lets http unload cleanly.
    CHECK_FALSE(rig.loader.unload("http", err, sizeof err));
    REQUIRE(rig.loader.unload("site", err, sizeof err));
    REQUIRE(rig.loader.unload("store", err, sizeof err));
    REQUIRE(rig.loader.unload("http", err, sizeof err));
    CHECK(rig.drv.srv_port == 0);
}

TEST_CASE("disconnect mid-PUT invokes store on_abort and releases write stream")
{
    WebRig rig;
    char err[64] = "";
    REQUIRE(rig.loader.load("store", err, sizeof err));

    const std::string partial =
        "PUT /flash/a.bin HTTP/1.1\r\n"
        "X-Upload-Token: secret-token\r\n"
        "Content-Length: 100\r\n\r\n"
        "part";
    rig.mux.on_driver_accept(0);
    rig.mux.on_driver_recv(0, reinterpret_cast<const uint8_t*>(partial.data()),
                           static_cast<uint32_t>(partial.size()));
    CHECK(rig.writing);

    // Client drops connection before sending all 100 bytes.
    rig.mux.on_driver_close(0, -1);
    CHECK_FALSE(rig.writing);
    CHECK(rig.flash_files.empty());
}

TEST_CASE("http starts listening automatically when KERNEL_EVT_NET_UP fires")
{
    WebRig rig;
    rig.drv.up = false;
    char err[64] = "";
    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(rig.drv.srv_port == 0);

    rig.drv.up = true;
    rig.loop.emit(KERNEL_EVT_NET_UP, "192.168.1.21");
    CHECK(rig.drv.srv_port == 80);
}

} // namespace
