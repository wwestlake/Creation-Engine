#pragma once

#include <string>

// Steam credentials that must never travel with a game: the Web API key. Stored per game, encrypted for the current Windows user
// (DPAPI) in a directory outside the project and outside any exported package. SteamCMD passwords are never stored: SteamCMD
// keeps its own login token after a successful interactive login.
namespace ce::steam
{
class SecretStore
{
public:
    // `directory` is an OS directory on a non-system drive chosen by the host application (not inside project data).
    explicit SecretStore(std::string directory) : directory_(std::move(directory)) {}
    bool Set(const std::string& game, const std::string& name, const std::string& value, std::string& error);
    bool Get(const std::string& game, const std::string& name, std::string& value) const;
    [[nodiscard]] bool Has(const std::string& game, const std::string& name) const;
    bool Clear(const std::string& game, const std::string& name);

private:
    [[nodiscard]] std::string PathFor(const std::string& game, const std::string& name) const;
    std::string directory_;
};
} // namespace ce::steam
