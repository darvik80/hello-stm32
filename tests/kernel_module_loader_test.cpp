#include "doctest.h"

#include <cstring>
#include <string>
#include <vector>

#include "kernel/event_loop.h"
#include "kernel/module_loader.h"

namespace {

struct FakeHttpApi {
    int (*register_route)(const char* path);
    int (*route_count)(void);
};

int g_http_inits   = 0;
int g_http_deinits = 0;
int g_site_inits   = 0;
int g_site_deinits = 0;
int g_routes       = 0;
int g_fail_init_rc = 0;

int fake_reg_route(const char*) { return ++g_routes; }
int fake_route_count()          { return g_routes; }

FakeHttpApi g_http_api{fake_reg_route, fake_route_count};

int http_init(const KernelApi*)
{
    ++g_http_inits;
    return 0;
}
void http_deinit() { ++g_http_deinits; g_routes = 0; }
void* http_get_fn(const char* name)
{
    if (std::strcmp(name, "http.v1") == 0) return &g_http_api;
    return nullptr;
}

const AppletModule kHttpMod = {
    KERNEL_ABI, "http", KERNEL_VERSION(1, 0, 0),
    nullptr, 0,
    http_init, http_deinit, http_get_fn
};

const char* const kSiteDeps[] = {"http"};
int site_init(const KernelApi* k)
{
    ++g_site_inits;
    auto* api = static_cast<FakeHttpApi*>(k->applet->get_function("http", "http.v1"));
    if (!api) return -1;
    api->register_route("/");
    return g_fail_init_rc;
}
void site_deinit() { ++g_site_deinits; }

const AppletModule kSiteMod = {
    KERNEL_ABI, "site", KERNEL_VERSION(1, 0, 0),
    kSiteDeps, 1,
    site_init, site_deinit, nullptr
};

// Cyclic pair: a -> b -> a
const char* const kADeps[] = {"modb"};
const char* const kBDeps[] = {"moda"};
const AppletModule kModA = {KERNEL_ABI, "moda", 1, kADeps, 1, nullptr, nullptr, nullptr};
const AppletModule kModB = {KERNEL_ABI, "modb", 1, kBDeps, 1, nullptr, nullptr, nullptr};

// Wrong ABI
const AppletModule kOldAbi = {3u, "legacy", 1, nullptr, 0, nullptr, nullptr, nullptr};

const AppletModule* resolve_native(const char* name, void*)
{
    if (std::strcmp(name, "http") == 0)   return &kHttpMod;
    if (std::strcmp(name, "site") == 0)   return &kSiteMod;
    if (std::strcmp(name, "moda") == 0)   return &kModA;
    if (std::strcmp(name, "modb") == 0)   return &kModB;
    if (std::strcmp(name, "legacy") == 0) return &kOldAbi;
    return nullptr;
}

struct TestRig {
    kernel::EventLoop    loop;
    kernel::ModuleLoader loader;
    KernelAppletApi      applet_api{};
    KernelApi            kapi{};

    static kernel::ModuleLoader* s_loader;

    TestRig()
    {
        g_http_inits = g_http_deinits = g_site_inits = g_site_deinits = g_routes = 0;
        g_fail_init_rc = 0;
        s_loader = &loader;

        applet_api.load         = [](const char* n, char* e, uint32_t c) { return s_loader->load(n, e, c) ? 1 : 0; };
        applet_api.unload       = [](const char* n, char* e, uint32_t c) { return s_loader->unload(n, e, c) ? 1 : 0; };
        applet_api.state        = [](const char* n) { return s_loader->state(n); };
        applet_api.get_function = [](const char* a, const char* f) { return s_loader->get_function(a, f); };
        applet_api.count        = []() { return s_loader->count(); };
        applet_api.info         = [](uint32_t i, KernelAppletStatus* o) { return s_loader->info(i, o) ? 1 : 0; };

        kapi.abi    = KERNEL_ABI;
        kapi.applet = &applet_api;

        kernel::ModuleLoader::Config cfg{};
        cfg.kernel_api = &kapi;
        cfg.loop       = &loop;
        cfg.native_fn  = resolve_native;
        loader.configure(cfg);
    }
};

kernel::ModuleLoader* TestRig::s_loader = nullptr;

} // namespace

TEST_SUITE("kernel_module_loader") {

TEST_CASE("loading dependent auto-loads dependency, exposes get_function and enforces refcount")
{
    TestRig rig;
    char err[64] = "";

    // Loading "site" automatically loads "http" first and registers a route via http.v1.
    REQUIRE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.state("site") == KERNEL_APP_RUNNING);
    CHECK(g_http_inits == 1);
    CHECK(g_site_inits == 1);
    CHECK(g_routes == 1);

    // Unloading "http" is refused while "site" depends on it.
    CHECK_FALSE(rig.loader.unload("http", err, sizeof err));
    CHECK(std::strstr(err, "in use") != nullptr);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);

    // Unload "site" first, then "http" succeeds.
    REQUIRE(rig.loader.unload("site", err, sizeof err));
    CHECK(g_site_deinits == 1);
    CHECK(rig.loader.state("site") == KERNEL_APP_STOPPED);

    REQUIRE(rig.loader.unload("http", err, sizeof err));
    CHECK(g_http_deinits == 1);
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
}

TEST_CASE("an applet registered before its first load is listed as stopped and loads later")
{
    TestRig rig;
    char err[64] = "";
    CHECK(rig.loader.register_stopped("site"));
    CHECK(rig.loader.register_stopped("http"));
    CHECK_FALSE(rig.loader.register_stopped("Bad-Name!"));

    CHECK(rig.loader.count() == 2);
    CHECK(rig.loader.state("site") == KERNEL_APP_STOPPED);
    KernelAppletStatus st{};
    REQUIRE(rig.loader.info(0, &st));
    CHECK(std::strcmp(st.name, "site") == 0);
    CHECK(st.state == KERNEL_APP_STOPPED);
    CHECK(st.mem_bytes == 0);

    // The stopped slot is reused by load, not duplicated.
    REQUIRE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.count() == 2);
    CHECK(rig.loader.state("site") == KERNEL_APP_RUNNING);
}

TEST_CASE("cyclic dependencies are rejected cleanly")
{
    TestRig rig;
    char err[64] = "";
    CHECK_FALSE(rig.loader.load("moda", err, sizeof err));
    CHECK(std::strstr(err, "cyclic") != nullptr);
    CHECK(rig.loader.state("moda") == KERNEL_APP_FAILED);
}

TEST_CASE("failed init rolls back dependency refcount")
{
    TestRig rig;
    g_fail_init_rc = -7;
    char err[64] = "";

    CHECK_FALSE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.state("site") == KERNEL_APP_FAILED);
    // "http" was loaded as a dependency, but refcount was rolled back so it can be unloaded.
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.unload("http", err, sizeof err));
}

TEST_CASE("missing image and wrong ABI are rejected")
{
    TestRig rig;
    char err[64] = "";

    CHECK_FALSE(rig.loader.load("ghost", err, sizeof err));
    CHECK(rig.loader.state("ghost") == KERNEL_APP_MISSING);

    CHECK_FALSE(rig.loader.load("legacy", err, sizeof err));
    CHECK(rig.loader.state("legacy") == KERNEL_APP_FAILED);
    CHECK(std::strstr(err, "ABI") != nullptr);
}

} // namespace
