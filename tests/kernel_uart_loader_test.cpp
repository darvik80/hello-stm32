#include "doctest.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "applet/applet_format.h"
#include "kernel/uart_loader.h"

namespace {

std::string b64_encode(const std::vector<uint8_t>& in)
{
    static const char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const uint32_t a = in[i];
        const uint32_t b = (i + 1 < in.size()) ? in[i + 1] : 0;
        const uint32_t c = (i + 2 < in.size()) ? in[i + 2] : 0;
        const uint32_t v = (a << 16) | (b << 8) | c;
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back((i + 1 < in.size()) ? kTab[(v >> 6) & 63] : '=');
        out.push_back((i + 2 < in.size()) ? kTab[v & 63] : '=');
    }
    return out;
}

struct FakeBoard {
    std::string tx_log;
    bool quiet = false;
    bool rebooted = false;
    int  wifi_connect_calls = 0;
    int  wifi_disconnect_calls = 0;
    std::string wifi_last_arg;

    std::map<std::string, std::vector<uint8_t>> files;
    std::string writing_path;
    std::vector<uint8_t> writing_buf;
    bool writing = false;

    KernelFsApi fs{};
    kernel::UartLoader::Hooks hooks{};
    kernel::UartLoader loader;

    static FakeBoard* s_self;

    FakeBoard()
    {
        s_self = this;
        fs.write_begin = [](KernelVolume, const char* path) -> int {
            if (s_self->writing) return 0;
            s_self->writing      = true;
            s_self->writing_path = path;
            s_self->writing_buf.clear();
            return 1;
        };
        fs.write_chunk = [](KernelVolume, const uint8_t* data, uint32_t len) -> int {
            if (!s_self->writing) return 0;
            s_self->writing_buf.insert(s_self->writing_buf.end(), data, data + len);
            return 1;
        };
        fs.write_end = [](KernelVolume) -> int {
            if (!s_self->writing) return 0;
            s_self->files[s_self->writing_path] = s_self->writing_buf;
            s_self->writing = false;
            return 1;
        };
        fs.write_abort = [](KernelVolume) {
            s_self->writing = false;
            s_self->writing_buf.clear();
        };
        fs.remove = [](KernelVolume, const char* path) -> int {
            return s_self->files.erase(path) > 0 ? 1 : 0;
        };
        fs.list_dir = [](KernelVolume, const char*, KernelDirCb cb, void* ctx) -> int {
            for (const auto& kv : s_self->files) {
                if (!cb(kv.first.c_str(), static_cast<uint32_t>(kv.second.size()), 0, ctx)) break;
            }
            return 1;
        };

        kernel::UartLoader::Hooks h{};
        h.tx        = [](const char* d, size_t n, void* c) { static_cast<FakeBoard*>(c)->tx_log.append(d, n); };
        h.set_quiet = [](bool q, void* c) { static_cast<FakeBoard*>(c)->quiet = q; };
        h.reboot    = [](void* c) { static_cast<FakeBoard*>(c)->rebooted = true; };
        h.boot      = [](const char* arg, char* out, size_t cap, void*) -> bool {
            if (arg[0] == '\0' || std::strcmp(arg, "normal") == 0 || std::strcmp(arg, "safe") == 0) {
                std::snprintf(out, cap, "ok:%s", arg);
                return true;
            }
            std::snprintf(out, cap, "usage: !BOOT [normal|safe]");
            return false;
        };
        h.fs        = &fs;
        h.ctx       = this;
        h.wifi      = [](const char* arg, char* out, size_t cap, void* c) -> bool {            auto* self = static_cast<FakeBoard*>(c);
            self->wifi_last_arg = arg;
            if (std::strcmp(arg, "connect") == 0) {
                ++self->wifi_connect_calls;
            } else if (std::strcmp(arg, "disconnect") == 0) {
                ++self->wifi_disconnect_calls;
            } else if (arg[0] != '\0' && std::strcmp(arg, "status") != 0) {
                std::snprintf(out, cap, "usage: !WIFI [status|connect|disconnect]\n");
                return false;
            }
            std::snprintf(out, cap, "!OK ready=1 wifi=up ssid=\"lab\" rssi=-52 ip=192.168.1.5\n");
            return true;
        };
        hooks       = h;
        loader.set_hooks(hooks);
    }

    std::string send(const std::string& line)
    {
        tx_log.clear();
        std::string full = line + "\n";
        loader.feed(reinterpret_cast<const uint8_t*>(full.data()), full.size());
        return tx_log;
    }
};

FakeBoard* FakeBoard::s_self = nullptr;

} // namespace

TEST_SUITE("kernel_uart_loader") {

TEST_CASE("PING responds and stray non-command lines are ignored")
{
    FakeBoard b;
    CHECK(b.send("hello noise").empty());
    CHECK(b.send("!PING") == "!OK PONG\n");
}

TEST_CASE("command names are case-insensitive")
{
    FakeBoard b;
    CHECK(b.send("!ping") == "!OK PONG\n");
    CHECK(b.send("!Ping") == "!OK PONG\n");
    CHECK(b.send("!pInG") == "!OK PONG\n");
}

TEST_CASE("PUT + Base64 chunks + END stores file with verified CRC-32 and toggles quiet mode")
{
    FakeBoard b;
    std::vector<uint8_t> payload(300);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>((i * 37u) & 0xFFu);

    const uint32_t total_crc = applet::crc32(payload.data(), payload.size());
    char cmd[128];
    std::snprintf(cmd, sizeof cmd, "!PUT flash apps/http.app %u %08x",
                  static_cast<unsigned>(payload.size()), total_crc);
    CHECK(b.send(cmd) == "!OK READY\n");
    CHECK(b.quiet);
    CHECK(b.loader.transfer_active());

    uint32_t seq = 0;
    for (size_t off = 0; off < payload.size(); off += 192) {
        const size_t n = (payload.size() - off < 192) ? (payload.size() - off) : 192;
        std::vector<uint8_t> chunk(payload.begin() + off, payload.begin() + off + n);
        const uint32_t ccrc = applet::crc32(chunk.data(), chunk.size());
        char dcmd[320];
        std::snprintf(dcmd, sizeof dcmd, "!D %u %08x %s",
                      seq, ccrc, b64_encode(chunk).c_str());
        char expect[32];
        std::snprintf(expect, sizeof expect, "!OK %u\n", seq);
        CHECK(b.send(dcmd) == expect);
        ++seq;
    }

    CHECK(b.send("!END") == "!OK STORED 300\n");
    CHECK_FALSE(b.quiet);
    CHECK_FALSE(b.loader.transfer_active());
    REQUIRE(b.files.count("apps/http.app") == 1);
    CHECK(b.files["apps/http.app"] == payload);

    CHECK(b.send("!LS flash") == "!OK apps/http.app:300\n");
    CHECK(b.send("!RM flash apps/http.app") == "!OK\n");
    CHECK(b.files.empty());
}

TEST_CASE("!BOOT forwards its argument and reports usage errors")
{
    FakeBoard b;
    CHECK(b.send("!BOOT") == "!OK ok:\n");
    CHECK(b.send("!BOOT normal") == "!OK ok:normal\n");
    CHECK(b.send("!BOOT bogus").rfind("!ERR usage", 0) == 0);
}

TEST_CASE("!WIFI defaults to status, forwards control verbs and rejects unknown ones")
{
    FakeBoard b;
    const std::string status = "!OK ready=1 wifi=up ssid=\"lab\" rssi=-52 ip=192.168.1.5\n";

    CHECK(b.send("!WIFI") == status);
    CHECK(b.wifi_last_arg.empty());

    CHECK(b.send("!WIFI status") == status);
    CHECK(b.wifi_last_arg == "status");

    CHECK(b.send("!WIFI connect") == status);
    CHECK(b.wifi_connect_calls == 1);

    CHECK(b.send("!WIFI disconnect") == status);
    CHECK(b.wifi_disconnect_calls == 1);

    const std::string bad = b.send("!WIFI scan");
    CHECK(bad.rfind("!ERR usage: !WIFI", 0) == 0);
    CHECK(b.wifi_connect_calls == 1);
    CHECK(b.wifi_disconnect_calls == 1);
}

TEST_CASE("!WIFI reports unavailability when no hook is bound")
{
    FakeBoard b;
    b.hooks.wifi = nullptr;
    b.loader.set_hooks(b.hooks);
    CHECK(b.send("!WIFI").rfind("!ERR wifi control unavailable", 0) == 0);
}

TEST_CASE("corrupted chunk CRC is rejected without corrupting transfer")
{
    FakeBoard b;
    std::vector<uint8_t> payload = {1, 2, 3, 4, 5};
    const uint32_t crc = applet::crc32(payload.data(), payload.size());

    char cmd[128];
    std::snprintf(cmd, sizeof cmd, "!PUT flash a.bin 5 %08x", crc);
    REQUIRE(b.send(cmd) == "!OK READY\n");

    char bad[128];
    std::snprintf(bad, sizeof bad, "!D 0 deadbeef %s", b64_encode(payload).c_str());
    CHECK(b.send(bad).rfind("!ERR chunk crc", 0) == 0);

    // Retry seq 0 with good CRC succeeds.
    char good[128];
    std::snprintf(good, sizeof good, "!D 0 %08x %s", crc, b64_encode(payload).c_str());
    CHECK(b.send(good) == "!OK 0\n");
    CHECK(b.send("!END") == "!OK STORED 5\n");
}

TEST_CASE("whole-file CRC mismatch aborts write and restores logs")
{
    FakeBoard b;
    std::vector<uint8_t> payload = {10, 20, 30};
    const uint32_t crc = applet::crc32(payload.data(), payload.size());

    REQUIRE(b.send("!PUT flash bad.bin 3 00000000") == "!OK READY\n");
    char good[128];
    std::snprintf(good, sizeof good, "!D 0 %08x %s", crc, b64_encode(payload).c_str());
    REQUIRE(b.send(good) == "!OK 0\n");

    CHECK(b.send("!END").rfind("!ERR file crc", 0) == 0);
    CHECK_FALSE(b.quiet);
    CHECK(b.files.empty());
}

} // namespace
