#include "ServerAccess.h"

#include <juce_cryptography/juce_cryptography.h>

namespace ce::gameplay
{
juce::String JoinSecret(const juce::String& password)
{
    const auto text = "djehuti-join-v1\n" + password;
    return juce::SHA256(text.toRawUTF8(), text.getNumBytesAsUTF8()).toHexString();
}

juce::String WorldTicket(const juce::String& key, const juce::String& player, int permissions)
{
    const auto text = "djehuti-world-ticket-v1\n" + key + "\n" + player + "\n" + juce::String(permissions);
    return juce::SHA256(text.toRawUTF8(), text.getNumBytesAsUTF8()).toHexString();
}

void ServerAccess::Reload()
{
    if (file_ == juce::File{} || !file_.existsAsFile() || file_.getLastModificationTime() == loaded_) return;
    juce::String error;
    if (!Load(file_, error)) juce::Logger::writeToLog("[server] " + error);
}

juce::String ServerAccess::ToString(Join join)
{
    return join == Join::open ? "open" : join == Join::password ? "password" : "accounts";
}

bool ServerAccess::FromString(const juce::String& text, Join& join)
{
    if (text == "accounts") join = Join::accounts;
    else if (text == "password") join = Join::password;
    else if (text == "open") join = Join::open;
    else return false;
    return true;
}

bool ServerAccess::Load(const juce::File& file, juce::String& error)
{
    file_ = file;
    if (!file.existsAsFile()) return true;
    loaded_ = file.getLastModificationTime();
    const auto document = file.getSize() <= 64 * 1024 ? juce::JSON::parse(file.loadFileAsString()) : juce::var();
    if (!document.isObject()) { error = "The server access file is not a JSON object."; return false; }
    Settings settings;
    settings.name = document.getProperty("name", settings.name).toString().substring(0, 64);
    if (!FromString(document.getProperty("join", "accounts").toString(), settings.join)) {
        error = "The server access file's join must be accounts, password or open.";
        return false;
    }
    settings.password = document.getProperty("password", "").toString();
    settings.announce = static_cast<bool>(document.getProperty("announce", false));
    if (const auto banned = document.getProperty("banned", {}); banned.isArray())
        for (const auto& name : *banned.getArray()) settings.banned.insert(name.toString());
    return Set(std::move(settings), error);
}

bool ServerAccess::Save(juce::String& error) const
{
    if (file_ == juce::File{}) return true;
    const auto settings = Get();
    auto* object = new juce::DynamicObject();
    object->setProperty("name", settings.name);
    object->setProperty("join", ToString(settings.join));
    object->setProperty("password", settings.password);
    object->setProperty("announce", settings.announce);
    juce::Array<juce::var> banned;
    for (const auto& name : settings.banned) banned.add(name);
    object->setProperty("banned", banned);
    if (file_.getParentDirectory().createDirectory() && file_.replaceWithText(juce::JSON::toString(juce::var(object)))) return true;
    error = "The server access file could not be written.";
    return false;
}

ServerAccess::Settings ServerAccess::Get() const
{
    std::lock_guard lock(mutex_);
    return settings_;
}

bool ServerAccess::Set(Settings settings, juce::String& error)
{
    const auto length = settings.password.getNumBytesAsUTF8();
    if (settings.join == Join::password && (length < 4 || length > 128)) {
        error = "A password server needs a password of 4 to 128 characters.";
        return false;
    }
    std::lock_guard lock(mutex_);
    settings_ = std::move(settings);
    return true;
}

bool ServerAccess::Banned(const juce::String& player) const
{
    std::lock_guard lock(mutex_);
    return settings_.banned.count(player) > 0;
}

void ServerAccess::Ban(const juce::String& player, bool banned)
{
    std::lock_guard lock(mutex_);
    if (banned) settings_.banned.insert(player);
    else settings_.banned.erase(player);
}
} // namespace ce::gameplay
