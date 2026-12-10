#include "SteamSecrets.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#endif

namespace fs = std::filesystem;

namespace ce::steam
{
namespace
{
std::string Clean(const std::string& text)
{
    std::string out;
    for (const unsigned char c : text) out += (std::isalnum(c) || c == '-' || c == '_') ? static_cast<char>(c) : '_';
    return out;
}
} // namespace

std::string SecretStore::PathFor(const std::string& game, const std::string& name) const
{
    return (fs::path(directory_) / ("steam-" + Clean(game) + "-" + Clean(name) + ".dat")).string();
}

bool SecretStore::Set(const std::string& game, const std::string& name, const std::string& value, std::string& error)
{
#ifdef _WIN32
    if (directory_.empty()) { error = "No secure credential directory is configured."; return false; }
    DATA_BLOB input{static_cast<DWORD>(value.size()), reinterpret_cast<BYTE*>(const_cast<char*>(value.data()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"Djehuti Steam credential", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        error = "Windows could not protect the credential.";
        return false;
    }
    std::error_code ignored;
    fs::create_directories(directory_, ignored);
    std::ofstream file(PathFor(game, name), std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(output.pbData), static_cast<std::streamsize>(output.cbData));
    LocalFree(output.pbData);
    if (!file) { error = "Could not write the credential file."; return false; }
    return true;
#else
    (void) game; (void) name; (void) value;
    error = "Secure credential storage is available on Windows only.";
    return false;
#endif
}

bool SecretStore::Get(const std::string& game, const std::string& name, std::string& value) const
{
#ifdef _WIN32
    std::ifstream file(PathFor(game, name), std::ios::binary);
    if (!file) return false;
    std::string blob((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    DATA_BLOB input{static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE*>(blob.data())};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return false;
    value.assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return true;
#else
    (void) game; (void) name; (void) value;
    return false;
#endif
}

bool SecretStore::Has(const std::string& game, const std::string& name) const
{
    std::error_code ignored;
    return fs::is_regular_file(PathFor(game, name), ignored);
}

bool SecretStore::Clear(const std::string& game, const std::string& name)
{
    std::error_code ignored;
    return fs::remove(PathFor(game, name), ignored);
}
} // namespace ce::steam
