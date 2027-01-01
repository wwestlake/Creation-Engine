#pragma once

#include <juce_core/juce_core.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ce::gameplay
{
constexpr int protocolVersion = 2;   // 2: input names the world state the client has loaded
constexpr std::size_t maximumPacketBytes = 64 * 1024;
constexpr std::size_t maximumPendingBytes = 512 * 1024;
constexpr int maximumConnections = 32;
constexpr int maximumPlayers = 256;
constexpr int maximumEntities = 4096;
constexpr int maximumRequestsPerTick = 4;
constexpr int maximumEventsPerPump = 96;
// Transient server-to-client events: how many one tick may send to one client, and how many a client holds undelivered.
constexpr int maximumTransientEventsPerTick = 64;
constexpr std::size_t maximumPendingTransientEvents = 256;
// A view is sent as cells split into 12 kB pieces and installed once it is whole. A region's geometry travels in its compact
// form, so a view of a large terrain is tens of megabytes, not the 4 MiB a whole-document limit used to allow.
constexpr std::size_t maximumSpatialSyncBytes = 64 * 1024 * 1024;
constexpr int maximumSpatialSyncParts = 5600;
constexpr int maximumSpatialEntities = 8192;
// Pieces go out at a bounded rate, so the time a synchronization may take grows with its size.
constexpr int spatialSyncSeconds(int parts) { return 8 + parts / 60; }

using Message = juce::var;

// What a client and server must share before a session starts: the application, its version, the content identity (the base
// content id combined with every enabled content layer), and the enabled layers themselves (id@version#digest, in load order),
// so a mismatched patch or mod is refused at connect with a sentence that names it (docs/CONTENT_LAYERS.md).
struct Compatibility {
    juce::String application, version, content;
    juce::StringArray layers;
    explicit operator bool() const { return application.isNotEmpty(); }
    Message Encode() const;
    bool Matches(const Message&) const;
    // Why `other` does not match, in words: which side lacks which layer version, or which identity differs. Empty when it matches.
    juce::String Mismatch(const Message& other) const;
};

// The identity of an authored game run from the project (the editor's --join client, a --project server): no package, so the
// project and game stand for the application, and the composed layers for the content.
inline Compatibility AuthoredCompatibility(const juce::String& project, const juce::String& game, const juce::String& content,
                                           const juce::StringArray& layers)
{
    return {"project:" + project + "/" + game, "authoring", content, layers};
}

Message Object(std::initializer_list<std::pair<const char*, Message>> fields = {});
// Content hash of a spatial region cell (FNV-1a, 64 bit) and its wire form (16 hex digits).
inline std::uint64_t SpatialCellHash(const std::string& bytes)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto c : bytes) { hash ^= static_cast<unsigned char>(c); hash *= 1099511628211ull; }
    return hash;
}
inline juce::String SpatialCellHashText(std::uint64_t hash) { return juce::String::toHexString(static_cast<juce::int64>(hash)).paddedLeft('0', 16); }
Message Get(const Message& message, const char* property);
void Put(Message& message, const char* property, Message value);
std::optional<Message> Decode(std::string_view wire, std::size_t limit = maximumPacketBytes);
std::string Encode(const Message& message);
bool ExactFields(const Message& message, std::initializer_list<const char*> fields);
std::optional<std::int64_t> Integer(const Message& value, std::int64_t low, std::int64_t high);
std::optional<juce::String> Text(const Message& value, int maximum, bool allowEmpty = false);
bool Identifier(const juce::String& value, int maximum = 64);
std::optional<double> Number(const Message& value, double limit);
// A request's typed argument list. The engine checks structure, types and size; what the values mean is the FRust handler's
// business. On the wire `args` is a JSON array whose elements are an integer, a number, a boolean, a string, or a non-empty
// array of numbers (integers when every element is an integer, otherwise floats).
struct Argument {
    enum class Kind { integer = 0, number = 1, boolean = 2, text = 3, floats = 4, integers = 5 };
    Kind kind = Kind::integer;
    std::int64_t integer = 0;
    double number = 0.0;
    bool boolean = false;
    std::string text;
    std::vector<float> floats;
    std::vector<std::int64_t> integers;

    static Argument Integer(std::int64_t v) { Argument a; a.kind = Kind::integer; a.integer = v; return a; }
    static Argument Number(double v) { Argument a; a.kind = Kind::number; a.number = v; return a; }
    static Argument Boolean(bool v) { Argument a; a.kind = Kind::boolean; a.boolean = v; return a; }
    static Argument Text(std::string v) { Argument a; a.kind = Kind::text; a.text = std::move(v); return a; }
    static Argument Floats(std::vector<float> v) { Argument a; a.kind = Kind::floats; a.floats = std::move(v); return a; }
    static Argument Integers(std::vector<std::int64_t> v) { Argument a; a.kind = Kind::integers; a.integers = std::move(v); return a; }
};
using Arguments = std::vector<Argument>;

// Resource limits for one request's arguments. A session policy can configure them; the defaults suit a game.
struct ArgumentLimits {
    std::size_t count = 32;          // arguments per request
    std::size_t textBytes = 1024;    // UTF-8 bytes in one text argument
    std::size_t elements = 4096;     // array elements across all arguments
    std::size_t bytes = 32 * 1024;   // decoded size across all arguments (8 per scalar or element, plus text bytes)
};

// Validates and decodes a wire `args` array; empty when anything is malformed or over a limit.
std::optional<Arguments> DecodeArguments(const Message& list, const ArgumentLimits& limits);
// The wire form of an argument list (a JSON array).
Message EncodeArguments(const Arguments& arguments);

// A transient server-to-client event (engine_gameplay_event_*): a name and typed values, delivered once, reliably and in order,
// to the clients it was sent to. It changes no replicated state and is not replayed after a resynchronisation.
// Wire: {"type":"event","seq":n,"tick":t,"name":"<identifier>","args":[...]} on the control lane.
struct TransientEvent {
    std::int64_t sequence = 0, tick = 0;
    std::string name;
    Arguments arguments;
};
Message EncodeTransientEvent(const TransientEvent& event);
std::optional<TransientEvent> DecodeTransientEvent(const Message& message, const ArgumentLimits& limits = {});

juce::String MakeProof(const juce::String& secret, const juce::String& challenge,
                        const juce::String& world, const juce::String& player);
bool VerifyProof(const juce::String& expected, const juce::String& received);
} // namespace ce::gameplay
