#pragma once

// Who may join a hosted or dedicated server, and what they may administer (docs/AUTHORITATIVE_GAMEPLAY.md, "Server access").
//
// Named accounts from the credentials file always need their own secret; only they can hold the admin or owner role. A server
// may additionally admit anyone who knows a shared join password, or anyone at all ("open"). Those players are identified only
// by the name they give, so they are always plain players. The sign-in handshake is unchanged: their secret is JoinSecret().
#include <juce_core/juce_core.h>

#include <mutex>
#include <set>

namespace ce::gameplay
{
// The sign-in secret a client derives from a shared join password ("" for an open server).
juce::String JoinSecret(const juce::String& password);

// What a named account may administer. The three are independent; "owner" grants all of them.
constexpr int permissionArchitect = 1; // create, configure and remove worlds
constexpr int permissionAdmin = 2;     // server settings, starting and stopping worlds, backups
constexpr int permissionModerator = 4; // remove and ban players
constexpr int allPermissions = permissionArchitect | permissionAdmin | permissionModerator;

// The secret that admits `player` with `permissions` to one run of one world. The coordinator hands it to a signed-in client;
// the world's process, which holds the same key, accepts it. The key never leaves the server machine.
juce::String WorldTicket(const juce::String& key, const juce::String& player, int permissions);

class ServerAccess final
{
public:
    enum class Join { accounts, password, open };

    struct Settings {
        juce::String name = "Strataforge server";
        Join join = Join::accounts;
        juce::String password;
        std::set<juce::String> banned;
        bool announce = false; // answer LAN discovery
    };

    // Reads `file` (absent: defaults) and remembers it for Save. False with `error` when it exists and is not valid.
    bool Load(const juce::File& file, juce::String& error);
    bool Save(juce::String& error) const;
    // Reads the file again when another process has written it since (a ban made in the lobby reaching a running world).
    void Reload();

    [[nodiscard]] Settings Get() const;
    // False when the settings are not usable (a password server without a password of 4 to 128 bytes).
    bool Set(Settings settings, juce::String& error);
    [[nodiscard]] bool Banned(const juce::String& player) const;
    void Ban(const juce::String& player, bool banned);

    static juce::String ToString(Join join);
    static bool FromString(const juce::String& text, Join& join);

private:
    mutable std::mutex mutex_;
    Settings settings_;
    juce::File file_;
    juce::Time loaded_;
};
} // namespace ce::gameplay
