/**
 * @file applet_v4_rpc_test.cpp
 * @brief Host tests for the `rpc` applet: the command filter of the `cmd` RPC and the
 *        guard that keeps the console from unloading applets whose code is on the stack.
 */

#include <string>
#include <vector>

#include "doctest.h"

#include "kernel/kernel_api.h"
#include "rpc/rpc_api.h"

extern const AppletModule kHostRpcModule;

namespace {

std::vector<std::string> g_unloaded;   ///< Names that reached the real kernel unload.

int fake_unload(const char* name, char*, uint32_t)
{
    g_unloaded.push_back(name ? name : "");
    return 1;
}

uint32_t fake_count() { return 0; }
int      fake_info(uint32_t, KernelAppletStatus*) { return 0; }

struct Fixture {
    KernelApi          k{};
    KernelAppletApi    applet{};
    KernelConsoleApi   console{};
    KernelFsApi        fs{};
    const RpcApiV1*    rpc = nullptr;

    Fixture()
    {
        applet.unload = fake_unload;
        applet.count  = fake_count;
        applet.info   = fake_info;
        k.console = &console;
        k.fs      = &fs;
        k.applet  = &applet;
        g_unloaded.clear();
        CHECK(kHostRpcModule.init(&k) == 0);
        rpc = static_cast<const RpcApiV1*>(kHostRpcModule.get_function(RPC_API_V1_NAME));
        CHECK(rpc != nullptr);
    }
    ~Fixture() { kHostRpcModule.deinit(); }

    std::string run(const char* line) const
    {
        char out[256] = {};
        CHECK(rpc->exec(line, out, sizeof out) == 0);
        return out;
    }
};

} // namespace

TEST_CASE("rpc: export table is versioned and unknown names are rejected")
{
    Fixture f;
    CHECK(f.rpc->version == 1u);
    CHECK(kHostRpcModule.get_function("nope.v1") == nullptr);
}

TEST_CASE("rpc: allowed commands run with or without the leading '!'")
{
    Fixture f;
    CHECK(f.run("PING") == "!OK PONG\n");
    CHECK(f.run("!PING") == "!OK PONG\n");
    CHECK(f.run("!APPS").rfind("!OK", 0) == 0);
}

TEST_CASE("rpc: the loader is case sensitive, so a lowercase command is never run")
{
    Fixture f;
    CHECK(f.run("!ping") == "!ERR unknown command\n");
    CHECK(g_unloaded.empty());
}

TEST_CASE("rpc: commands that stream data or reboot are refused")
{
    Fixture f;
    const char* refused[] = {"PUT flash apps/x.app 10 00000000", "D 0 00000000 AAAA", "END",
                             "ABORT", "RM flash apps/x.app", "REBOOT", "!REBOOT"};
    for (const char* line : refused) {
        CAPTURE(line);
        CHECK(f.run(line) == "!ERR command not allowed over RPC\n");
    }
}

TEST_CASE("rpc: a word that only starts like an allowed command is refused")
{
    Fixture f;
    CHECK(f.run("PINGS") == "!ERR command not allowed over RPC\n");
    CHECK(f.run("STARTX rpc") == "!ERR command not allowed over RPC\n");
}

TEST_CASE("rpc: applets on the call stack cannot be stopped from the console")
{
    Fixture f;
    for (const char* name : {"rpc", "iot", "coap", "mqtt"}) {
        CAPTURE(name);
        const std::string line = std::string("STOP ") + name;
        const std::string reply = f.run(line.c_str());
        CHECK(reply.find("is stopped with the applet RPC") != std::string::npos);
    }
    CHECK(g_unloaded.empty());
}

TEST_CASE("rpc: other applets are stopped through the kernel")
{
    Fixture f;
    CHECK(f.run("STOP http").rfind("!OK", 0) == 0);
    REQUIRE(g_unloaded.size() == 1);
    CHECK(g_unloaded[0] == "http");
}

TEST_CASE("rpc: bad input is reported as -1, not as a console reply")
{
    Fixture f;
    char out[16] = {};
    CHECK(f.rpc->exec(nullptr, out, sizeof out) == -1);
    const std::string too_long(301, 'A');
    CHECK(f.rpc->exec(too_long.c_str(), out, sizeof out) == -1);
    CHECK(f.rpc->exec("PING", nullptr, 0) == -1);
}
