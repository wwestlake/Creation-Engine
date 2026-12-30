#pragma once

// Finding servers on the local network (docs/AUTHORITATIVE_GAMEPLAY.md, "LAN discovery"). A server that announces itself
// answers a small UDP query on one of a few fixed ports; a client broadcasts the query and collects the answers. The answer
// carries only what a server list shows. Joining is the ordinary authenticated connection.
#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <vector>

namespace ce::gameplay::lan
{
constexpr int firstPort = 47777;
constexpr int portCount = 8; // servers sharing one machine each take their own

struct ServerInfo {
    juce::String address; // filled by the browser from where the answer came
    juce::String name, world, version;
    int port = 0, players = 0, capacity = 0;
    int worlds = 0; // a server lobby: how many worlds it offers (0 for a single world)
    bool password = false, open = false;
};

class Responder final
{
public:
    Responder();
    ~Responder();
    bool Start(juce::String& error);
    // Answers any waiting queries without blocking. `describe` is called only when there is one.
    void Pump(const std::function<ServerInfo()>& describe);

private:
    std::unique_ptr<juce::DatagramSocket> socket_;
};

// Blocks for `timeoutMs` and returns each server once.
std::vector<ServerInfo> Browse(int timeoutMs);
} // namespace ce::gameplay::lan
