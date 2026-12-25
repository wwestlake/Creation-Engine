#include "Plugins/GamePlugins.h"

#include <cstdio>
#include <cstdlib>
#include <map>

using namespace ce::plugins;

namespace {
void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "GamePluginsSmoke failure: %s\n", message); std::exit(1); }
}

struct Files {
    std::map<std::string, std::string> data;
    std::vector<std::string> names() const { std::vector<std::string> r; for (const auto& [k, v] : data) { (void)v; r.push_back(k); } return r; }
    Catalog::Read reader() const {
        return [this](const std::string& path, std::string& text) {
            const auto found = data.find(path);
            if (found == data.end()) return false;
            text = found->second;
            return true;
        };
    }
};

bool Discover(const Files& files, Catalog& catalog, std::string& error)
{
    return catalog.Discover(files.names(), "code/", files.reader(), error);
}
} // namespace

int main()
{
    Files files;
    files.data["code/plugins/rules.plugin.json"] = R"({"name":"rules","version":"1.0.0","side":"server","module":"rules.frust","requires":["math-helpers"],"capabilities":["engine_object_spawn","engine_current_tick"]})";
    files.data["code/plugins/rules.frust"] = "extern fn engine_object_spawn(d: String, x: f64, y: f64, z: f64) -> String;\nextern fn engine_current_tick() -> i64;\n";
    files.data["code/plugins/math-helpers.plugin.json"] = R"({"name":"math-helpers","version":"1.0.0","side":"shared","module":"math.frust","capabilities":["engine_lod_level"]})";
    files.data["code/plugins/math.frust"] = "extern fn engine_lod_level(a: f64, b: f64, c: i64, d: f64, e: i64) -> i64;\n";
    files.data["code/plugins/foliage.plugin.json"] = R"({"name":"foliage","version":"1.0.0","side":"client","module":"foliage.frust","requires":["math-helpers"],"capabilities":["engine_client_decor_spawn"]})";
    files.data["code/plugins/foliage.frust"] = "// extern fn engine_object_spawn is only a comment here\nextern fn engine_client_decor_spawn(d: String, x: f64, y: f64, z: f64) -> String;\n";
    Catalog catalog;
    std::string error;
    Expect(Discover(files, catalog, error), error.c_str());
    Expect(catalog.All().size() == 3, "three plugins discovered");

    const auto server = catalog.LoadOrder(true);
    Expect(server.size() == 2 && server[0]->name == "math-helpers" && server[1]->name == "rules", "server loads shared then server plugins, dependencies first");
    const auto client = catalog.LoadOrder(false);
    Expect(client.size() == 2 && client[0]->name == "math-helpers" && client[1]->name == "foliage", "client loads shared then client plugins");

    // A client plugin may not use an authoritative function, even if it declares it.
    auto bad = files;
    bad.data["code/plugins/foliage.plugin.json"] = R"({"name":"foliage","version":"1.0.0","side":"client","module":"foliage.frust","capabilities":["engine_object_spawn"]})";
    Catalog refused;
    Expect(!Discover(bad, refused, error) && error.find("may not use engine_object_spawn") != std::string::npos, "client plugin must not declare a server capability");

    // Using an undeclared function is refused.
    bad = files;
    bad.data["code/plugins/math.frust"] += "extern fn engine_current_tick() -> i64;\n";
    Expect(!Discover(bad, refused, error) && error.find("without declaring") != std::string::npos, "undeclared extern must be refused");

    // Dependencies: missing, wrong side, cyclic.
    bad = files;
    bad.data["code/plugins/foliage.plugin.json"] = R"({"name":"foliage","version":"1.0.0","side":"client","module":"foliage.frust","requires":["rules"],"capabilities":["engine_client_decor_spawn"]})";
    Expect(!Discover(bad, refused, error) && error.find("cannot require rules") != std::string::npos, "a client plugin must not depend on a server plugin");
    bad = files;
    bad.data["code/plugins/rules.plugin.json"] = R"({"name":"rules","version":"1","side":"server","module":"rules.frust","requires":["ghost"],"capabilities":["engine_object_spawn","engine_current_tick"]})";
    Expect(!Discover(bad, refused, error) && error.find("not installed") != std::string::npos, "a missing dependency must be refused");
    bad = files;
    bad.data["code/plugins/math-helpers.plugin.json"] = R"({"name":"math-helpers","version":"1","side":"shared","module":"math.frust","requires":["math-helpers"],"capabilities":["engine_lod_level"]})";
    Expect(!Discover(bad, refused, error) && error.find("cycle") != std::string::npos, "a dependency cycle must be refused");

    // Content identity: a descriptor that declares its module's SHA-256 accepts exactly that module, so a stale or
    // edited install is refused instead of silently running.
    {
        Files hashed = files;
        Catalog probe;
        Expect(Discover(hashed, probe, error), error.c_str());
        const auto realHash = probe.Find("math-helpers")->contentHash;
        Expect(realHash.size() == 64, "content hash is a SHA-256 hex string");
        hashed.data["code/plugins/math-helpers.plugin.json"] = "{\"name\":\"math-helpers\",\"version\":\"1.0.0\",\"side\":\"shared\",\"module\":\"math.frust\",\"sourceHash\":\"" + realHash + "\",\"capabilities\":[\"engine_lod_level\"]}";
        Catalog accepted;
        Expect(Discover(hashed, accepted, error), error.c_str());
        Expect(accepted.Find("math-helpers")->sourceHash == realHash, "the declared hash is kept");
        hashed.data["code/plugins/math.frust"] += "// an old install would differ here\n";
        Catalog stale;
        Expect(!Discover(hashed, stale, error) && error.find("stale or damaged") != std::string::npos, "a module that no longer matches its descriptor hash must be refused");
    }

    // Unknown functions belong to no side.
    Expect(!SideMayUse(Side::server, "engine_made_up") && !SideMayUse(Side::client, "engine_gameplay_write_int") && SideMayUse(Side::server, "engine_gameplay_write_int"),
           "capability sets");
    Expect(SideMayUse(Side::server, "engine_ledger_transfer") && SideMayUse(Side::server, "engine_ledger_balance") && SideMayUse(Side::server, "engine_currency_format")
               && !SideMayUse(Side::client, "engine_ledger_balance"),
           "server plugins may use the token ledger and currency formatting; clients may not");
    // JSON queries are for any plugin; session parameters are read by the server.
    Expect(SideMayUse(Side::server, "engine_json_number") && SideMayUse(Side::client, "engine_json_text")
               && SideMayUse(Side::server, "engine_session_parameter") && !SideMayUse(Side::client, "engine_session_parameter"),
           "json and session capabilities");
    std::printf("GamePluginsSmoke passed.\n");
    return 0;
}
