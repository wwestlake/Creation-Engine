#include "LanDiscovery.h"

namespace ce::gameplay::lan
{
namespace
{
constexpr const char* query = "DJEHUTI-LAN-1?";
constexpr int maximumAnswerBytes = 1024;

juce::String Encode(const ServerInfo& info)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("djehuti", 1);
    object->setProperty("name", info.name.substring(0, 64));
    object->setProperty("world", info.world.substring(0, 64));
    object->setProperty("version", info.version.substring(0, 32));
    object->setProperty("port", info.port);
    object->setProperty("players", info.players);
    object->setProperty("capacity", info.capacity);
    object->setProperty("worlds", info.worlds);
    object->setProperty("password", info.password);
    object->setProperty("open", info.open);
    return juce::JSON::toString(juce::var(object), true);
}
} // namespace

Responder::Responder() = default;
Responder::~Responder() = default;

bool Responder::Start(juce::String& error)
{
    for (int port = firstPort; port < firstPort + portCount; ++port) {
        auto socket = std::make_unique<juce::DatagramSocket>(true);
        socket->setEnablePortReuse(false);
        if (socket->bindToPort(port)) { socket_ = std::move(socket); return true; }
    }
    error = "No LAN discovery port is free.";
    return false;
}

void Responder::Pump(const std::function<ServerInfo()>& describe)
{
    // Bounded per call, so a flood of queries cannot hold the server's tick.
    for (int i = 0; socket_ && i < 8 && socket_->waitUntilReady(true, 0) == 1; ++i) {
        char buffer[64] = {};
        juce::String sender;
        int port = 0;
        const auto read = socket_->read(buffer, sizeof(buffer) - 1, false, sender, port);
        if (read <= 0) return;
        if (juce::String::fromUTF8(buffer, read) != query) continue;
        const auto answer = Encode(describe());
        socket_->write(sender, port, answer.toRawUTF8(), static_cast<int>(answer.getNumBytesAsUTF8()));
    }
}

std::vector<ServerInfo> Browse(int timeoutMs)
{
    std::vector<ServerInfo> found;
    juce::DatagramSocket socket(true);
    if (!socket.bindToPort(0)) return found;
    // Loopback (this machine), the limited broadcast, and each interface's own broadcast address: Windows sends the limited
    // broadcast from one interface only, which may not be the one on the player's network.
    juce::StringArray targets{"127.0.0.1", "255.255.255.255"};
    for (const auto& address : juce::IPAddress::getAllAddresses()) {
        const auto broadcast = juce::IPAddress::getInterfaceBroadcastAddress(address);
        if (!broadcast.isNull()) targets.addIfNotAlreadyThere(broadcast.toString());
    }
    for (const auto& target : targets)
        for (int port = firstPort; port < firstPort + portCount; ++port)
            socket.write(target, port, query, static_cast<int>(std::strlen(query)));

    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(juce::jmax(0, timeoutMs));
    while (found.size() < 64) {
        const auto remaining = static_cast<int>(deadline - juce::Time::getMillisecondCounter());
        if (remaining <= 0 || socket.waitUntilReady(true, remaining) != 1) break;
        char buffer[maximumAnswerBytes] = {};
        juce::String sender;
        int port = 0;
        const auto read = socket.read(buffer, sizeof(buffer), false, sender, port);
        if (read <= 0) continue;
        const auto answer = juce::JSON::parse(juce::String::fromUTF8(buffer, read));
        if (static_cast<int>(answer.getProperty("djehuti", 0)) != 1) continue;
        ServerInfo info;
        info.address = sender;
        info.name = answer.getProperty("name", "").toString().substring(0, 64);
        info.world = answer.getProperty("world", "").toString().substring(0, 64);
        info.version = answer.getProperty("version", "").toString().substring(0, 32);
        info.port = static_cast<int>(answer.getProperty("port", 0));
        info.players = static_cast<int>(answer.getProperty("players", 0));
        info.capacity = static_cast<int>(answer.getProperty("capacity", 0));
        info.worlds = static_cast<int>(answer.getProperty("worlds", 0));
        info.password = static_cast<bool>(answer.getProperty("password", false));
        info.open = static_cast<bool>(answer.getProperty("open", false));
        if (info.port < 1 || info.port > 65535) continue;
        // One server may answer on several addresses (loopback and its own network address).
        const auto same = [&](const ServerInfo& other) { return other.port == info.port && other.world == info.world && other.name == info.name; };
        if (std::none_of(found.begin(), found.end(), same)) found.push_back(std::move(info));
    }
    return found;
}
} // namespace ce::gameplay::lan
