#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

namespace ce::cinematics
{
// Cinematic sequence asset and evaluator (Order 005, Phase 8; work packages CIN-00/CIN-01 of the Cinematic Production System plan).
// A sequence is authored data: bindings (who is directed) hold tracks, tracks hold sections, sections hold keyed channels.
// Evaluating a sequence at a time is a pure function of the data: it yields property writes, the active camera and nothing else,
// so the editor, a standalone game and an offline render evaluate identically and nothing here depends on a renderer or UI.
// Time is an integer count of ticks (ticksPerSecond is fixed, divisible by every common frame rate); the frame rate is display
// metadata only. Physics is never driven by render time: a sequence that commands machinery does so through events.
constexpr std::int64_t ticksPerSecond = 24000;
constexpr int sequenceVersion = 1;

struct Rational
{
    int numerator = 30;
    int denominator = 1;
    [[nodiscard]] double Value() const { return denominator != 0 ? static_cast<double>(numerator) / denominator : 0.0; }
};

enum class Interpolation { step, linear, smooth }; // smooth: Hermite using the keys' tangents (zero tangents ease in and out)

struct Key
{
    std::int64_t tick = 0; // relative to the start of the section
    double value = 0.0;
    Interpolation interpolation = Interpolation::linear;
    double inTangent = 0.0;  // value per second
    double outTangent = 0.0;
    std::string text;        // payload of an event key
};

struct Channel
{
    std::string name; // a component of the track's property (x, y, z, value ...) or empty for a single-valued track
    std::vector<Key> keys; // ascending by tick
};

struct Section
{
    std::string id;
    std::int64_t start = 0, end = 0; // in the track's time; the section is active on [start, end)
    std::vector<Channel> channels;
    std::string camera;   // camera-cut sections: the binding id that becomes the active camera
    std::string nested;   // nested sections: the id of another sequence, evaluated inside this section
    std::int64_t nestedOffset = 0; // the nested sequence's time at this section's start
};

enum class TrackKind { property, event, cameraCut, nested };

struct Track
{
    std::string id;
    TrackKind kind = TrackKind::property;
    std::string property; // property tracks: "position", "rotation", "scale", or a named property; channels give the components
    bool muted = false;
    std::vector<Section> sections;
};

struct Binding
{
    std::string id;
    std::string name;
    std::string target; // a scene instance id, or a runtime role the host resolves; empty for a binding with no object (cuts, events)
    bool required = true; // a missing required target is reported; an optional one is skipped
    std::vector<Track> tracks;
};

struct Sequence
{
    std::string id;
    std::string name;
    int version = sequenceVersion;
    Rational frameRate;
    std::int64_t length = 0; // ticks
    std::vector<Binding> bindings;

    [[nodiscard]] static std::int64_t SecondsToTicks(double seconds) { return static_cast<std::int64_t>(std::llround(seconds * ticksPerSecond)); }
    [[nodiscard]] static double TicksToSeconds(std::int64_t ticks) { return static_cast<double>(ticks) / static_cast<double>(ticksPerSecond); }

    // Authored data in, authored data out. FromVar refuses a malformed or future-version document with a sentence in `error`.
    [[nodiscard]] juce::var ToVar() const;
    static bool FromVar(const juce::var& document, Sequence& out, juce::String& error);
};

// Other sequences a nested section may use, by id.
using SequenceLibrary = std::map<std::string, Sequence>;

// What is wrong with a sequence, one sentence each: duplicate ids, unsorted keys, empty or inverted sections, cuts to bindings that
// do not exist, nested sequences that are missing or form a cycle. Empty means valid.
std::vector<std::string> Validate(const Sequence& sequence, const SequenceLibrary& library);

struct PropertyWrite
{
    std::string binding; // binding id
    std::string target;
    std::string property; // "position.x", "rotation.y", "light.intensity" ...
    double value = 0.0;
};

struct Evaluation
{
    std::vector<PropertyWrite> writes; // in binding then track order; a later track overrides an earlier one for the same property
    std::string camera;                // active camera binding id, empty if no cut is active
};

// Samples the sequence at `tick`. Muted tracks are skipped; nested sequences are evaluated at their local time (depth is limited).
Evaluation Evaluate(const Sequence& sequence, const SequenceLibrary& library, std::int64_t tick);

struct SequenceEvent
{
    std::string binding;
    std::string name;
    std::int64_t tick = 0;
};

// Events whose key lies in (from, to] going forward: an event is never fired twice by playing across the same interval, and seeking
// (which the player does not report through here) never fires events.
std::vector<SequenceEvent> EventsCrossed(const Sequence& sequence, const SequenceLibrary& library, std::int64_t from, std::int64_t to);

// What a sequence needs from the world it directs. The world side resolves, reads and writes; the sequence side never touches an
// object directly, so the same sequence runs against the editor scene, a standalone game or a test double.
class Applier
{
public:
    virtual ~Applier() = default;
    virtual bool Resolve(const std::string& target) = 0;
    virtual bool Read(const std::string& target, const std::string& property, double& value) = 0;
    virtual void Write(const std::string& target, const std::string& property, double value) = 0;
    virtual void Event(const std::string& binding, const std::string& name) = 0;
};

enum class EndPolicy { hold, restore, loop };

class Player
{
public:
    Player(Sequence sequence, SequenceLibrary library, Applier& applier);

    // Bindings that do not resolve, as "binding: target". Required ones make Start fail.
    bool Start(EndPolicy policy, std::vector<std::string>& missing);
    void Stop(); // applies the end policy's restore (if any) and halts
    void Pause(bool paused) { paused_ = paused; }
    // Seeks without firing events and applies the pose at that time.
    void Seek(std::int64_t tick);
    // Advances by simulation time and applies the result; fires the events crossed. Returns false once a non-looping sequence ended.
    bool Advance(double seconds);

    [[nodiscard]] bool Playing() const noexcept { return playing_; }
    [[nodiscard]] std::int64_t Tick() const noexcept { return tick_; }
    [[nodiscard]] const std::string& ActiveCamera() const noexcept { return camera_; }
    // The target (scene object or virtual camera) the active camera binding is bound to; empty with no active camera.
    [[nodiscard]] const std::string& ActiveCameraTarget() const noexcept { return cameraTarget_; }

private:
    void Apply(std::int64_t tick);
    Sequence sequence_;
    SequenceLibrary library_;
    Applier& applier_;
    EndPolicy policy_ = EndPolicy::hold;
    std::map<std::pair<std::string, std::string>, double> baseline_; // (target, property) before the sequence first wrote it
    std::map<std::string, bool> resolved_;
    std::string camera_, cameraTarget_;
    std::int64_t tick_ = 0;
    double carry_ = 0.0;
    bool playing_ = false, paused_ = false;
};
} // namespace ce::cinematics
