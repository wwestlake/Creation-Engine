#pragma once

#include <functional>
#include <string>
#include <vector>

// Game plugins (Order 005, Phase 3). A plugin is a FRust module in the game's code folder with a descriptor beside it:
//
//   <code root>plugins/<name>.plugin.json   {"name","version","side","module","requires":[...],"capabilities":[...]}
//   <code root>plugins/<module>.frust       the module itself
//
// `side` says where it runs: "server" (authoritative: the simulation, persistence, other players), "client" (presentation: what one
// player sees and hears, never what is true) or "shared" (pure helpers both sides may use). Every host function a module declares
// with `extern fn` must be listed in `capabilities`, and every capability must be one the plugin's side may have. A client plugin
// therefore cannot reach an authoritative function, and a decorative effect never needs a replicated entity: the client creates it
// locally from what the server already replicates.
namespace ce::plugins
{
enum class Side { server, client, shared };

const char* SideName(Side side) noexcept;

// Which host functions each side may use. A function belongs to exactly one set; the shared set is pure or read-only.
bool IsSharedCapability(const std::string& name);
bool IsServerCapability(const std::string& name);
bool IsClientCapability(const std::string& name);
// May a plugin on `side` use this capability?
bool SideMayUse(Side side, const std::string& capability);

struct Descriptor
{
    std::string name, version, module, source;
    std::string sourceHash;   // declared SHA-256 of the module text (optional in the descriptor)
    std::string contentHash;  // SHA-256 of the module text actually installed
    Side side = Side::shared;
    std::vector<std::string> requires_, capabilities;
};

class Catalog
{
public:
    using Read = std::function<bool(const std::string& path, std::string& text)>;

    // Finds every plugin under `root` (e.g. "engine/games/<id>/code/") among `entries`, reads and validates it. On failure returns
    // false with one sentence in `error`; nothing is partly installed.
    bool Discover(const std::vector<std::string>& entries, const std::string& root, const Read& read, std::string& error);

    [[nodiscard]] const std::vector<Descriptor>& All() const noexcept { return plugins_; }
    // The plugins a runtime of this kind loads (a server: server and shared; a client: client and shared), dependencies first.
    [[nodiscard]] std::vector<const Descriptor*> LoadOrder(bool server) const;
    [[nodiscard]] const Descriptor* Find(const std::string& name) const;

private:
    std::vector<Descriptor> plugins_;
};

// The `extern fn` names a module declares.
std::vector<std::string> DeclaredExterns(const std::string& source);
} // namespace ce::plugins
