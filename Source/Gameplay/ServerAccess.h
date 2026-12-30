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
};
} // namespace ce::gameplay
