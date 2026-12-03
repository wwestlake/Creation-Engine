#include "Cinematics/Sequence.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace ce::cinematics;

static void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "SequenceSmoke failure: %s\n", message); std::exit(1); }
}

static bool Near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

static Key K(double seconds, double value, Interpolation i = Interpolation::linear, std::string text = {})
{
    Key key;
    key.tick = Sequence::SecondsToTicks(seconds);
    key.value = value;
    key.interpolation = i;
    key.text = std::move(text);
    return key;
}

// A world of named objects holding numeric properties; records every write and event, so what a sequence did is observable.
struct World : Applier
{
    std::map<std::string, std::map<std::string, double>> objects;
    std::vector<std::string> events;
    bool Resolve(const std::string& target) override { return objects.count(target) != 0; }
    bool Read(const std::string& target, const std::string& property, double& value) override
    {
        const auto o = objects.find(target);
        if (o == objects.end()) return false;
        const auto p = o->second.find(property);
        value = p == o->second.end() ? 0.0 : p->second;
        return true;
    }
    void Write(const std::string& target, const std::string& property, double value) override { objects[target][property] = value; }
    void Event(const std::string& binding, const std::string& name) override { events.push_back(binding + ":" + name); }
};

static Sequence Shot()
{
    Sequence s;
    s.id = "shot-a";
    s.name = "Shot A";
    s.frameRate = {30, 1};
    s.length = Sequence::SecondsToTicks(10.0);

    Binding crate{"b-crate", "Crate", "crate", true, {}};
    Track move{"t-move", TrackKind::property, "position", false, {}};
    Section section{"s-move", 0, s.length, {}, "", "", 0};
    section.channels.push_back({"x", {K(0, 0.0), K(10, 20.0)}});
    section.channels.push_back({"y", {K(0, 0.0, Interpolation::smooth), K(10, 10.0, Interpolation::smooth)}});
    move.sections.push_back(section);
    crate.tracks.push_back(move);
    Track fire{"t-fire", TrackKind::event, "", false, {}};
    Section events{"s-events", 0, s.length, {}, "", "", 0};
    events.channels.push_back({"events", {K(2, 0, Interpolation::step, "start-machine"), K(6, 0, Interpolation::step, "stop-machine")}});
    fire.sections.push_back(events);
    crate.tracks.push_back(fire);
    s.bindings.push_back(crate);

    Binding camA{"b-cam-a", "Camera A", "cam-a", true, {}};
    Binding camB{"b-cam-b", "Camera B", "cam-b", true, {}};
    Binding director{"b-director", "Director", "", true, {}};
    Track cuts{"t-cuts", TrackKind::cameraCut, "", false, {}};
    cuts.sections.push_back({"cut-1", 0, Sequence::SecondsToTicks(4), {}, "b-cam-a", "", 0});
    cuts.sections.push_back({"cut-2", Sequence::SecondsToTicks(4), s.length, {}, "b-cam-b", "", 0});
    director.tracks.push_back(cuts);
    s.bindings.push_back(camA);
    s.bindings.push_back(camB);
    s.bindings.push_back(director);
    return s;
}

int main()
{
    const auto shot = Shot();
    SequenceLibrary library;
    Expect(Validate(shot, library).empty(), "a well-formed sequence validates");

    // Sampling: linear, smooth, holding outside keys, and nothing written outside a section.
    auto e = Evaluate(shot, library, Sequence::SecondsToTicks(5));
    double x = -1, y = -1;
    for (const auto& w : e.writes) { if (w.property == "position.x") x = w.value; if (w.property == "position.y") y = w.value; }
    Expect(Near(x, 10.0), "linear halfway is half");
    Expect(Near(y, 5.0, 1e-9), "smooth (zero tangents) is symmetric: halfway is half");
    e = Evaluate(shot, library, Sequence::SecondsToTicks(1));
    for (const auto& w : e.writes) if (w.property == "position.y") y = w.value;
    Expect(y > 0.0 && y < 1.0, "smooth eases in: a tenth of the way in is much less than a tenth of the value");

    // Cuts select the camera; the later section wins on overlap.
    Expect(Evaluate(shot, library, Sequence::SecondsToTicks(1)).camera == "b-cam-a", "the first cut is camera A");
    Expect(Evaluate(shot, library, Sequence::SecondsToTicks(4)).camera == "b-cam-b", "the cut at four seconds is camera B");

    // Events fire once per crossing, in order, and never twice for the same interval.
    const auto crossed = EventsCrossed(shot, library, Sequence::SecondsToTicks(1), Sequence::SecondsToTicks(7));
    Expect(crossed.size() == 2 && crossed[0].name == "start-machine" && crossed[1].name == "stop-machine", "both events cross in order");
    Expect(EventsCrossed(shot, library, Sequence::SecondsToTicks(2), Sequence::SecondsToTicks(6)).size() == 1, "an event exactly at the start of an interval is excluded, at its end included");

    // Save and reload: an identical document, and identical evaluation.
    juce::String error;
    Sequence reloaded;
    const auto text = juce::JSON::toString(shot.ToVar());
    Expect(Sequence::FromVar(juce::JSON::parse(text), reloaded, error), "the saved sequence reloads");
    Expect(juce::JSON::toString(reloaded.ToVar()) == text, "a reloaded sequence saves identically");
    const auto again = Evaluate(reloaded, library, Sequence::SecondsToTicks(3.3));
    const auto first = Evaluate(shot, library, Sequence::SecondsToTicks(3.3));
    Expect(again.writes.size() == first.writes.size() && Near(again.writes[0].value, first.writes[0].value, 1e-12), "evaluation is identical after reload");
    auto future = shot.ToVar();
    future.getDynamicObject()->setProperty("version", 99);
    Expect(!Sequence::FromVar(future, reloaded, error) && error.contains("version"), "a future version is refused with a reason");
    Expect(!Sequence::FromVar(juce::var(), reloaded, error), "garbage is refused");

    // Validation finds authoring mistakes.
    auto broken = shot;
    broken.bindings[3].tracks[0].sections[0].camera = "b-nowhere";
    broken.bindings[0].tracks[0].sections[0].channels[0].keys.push_back(K(5, 1.0));
    broken.bindings[0].tracks[0].sections[0].end = 0;
    const auto problems = Validate(broken, library);
    Expect(problems.size() >= 3, "a missing camera, unordered keys and an inverted section are all reported");

    // Nested sequences: a subsequence runs inside a section at an offset; cycles are rejected.
    Sequence inner;
    inner.id = "inner";
    inner.length = Sequence::SecondsToTicks(4);
    Binding lamp{"b-lamp", "Lamp", "lamp", true, {}};
    Track glow{"t-glow", TrackKind::property, "light", false, {}};
    Section glowing{"s-glow", 0, inner.length, {}, "", "", 0};
    glowing.channels.push_back({"intensity", {K(0, 0.0), K(4, 8.0)}});
    glow.sections.push_back(glowing);
    lamp.tracks.push_back(glow);
    inner.bindings.push_back(lamp);
    library["inner"] = inner;
    Sequence master;
    master.id = "master";
    master.length = Sequence::SecondsToTicks(20);
    Binding stage{"b-stage", "Stage", "", true, {}};
    Track sub{"t-sub", TrackKind::nested, "", false, {}};
    sub.sections.push_back({"s-sub", Sequence::SecondsToTicks(10), Sequence::SecondsToTicks(14), {}, "", "inner", 0});
    stage.tracks.push_back(sub);
    master.bindings.push_back(stage);
    Expect(Validate(master, library).empty(), "a nested sequence validates");
    const auto nested = Evaluate(master, library, Sequence::SecondsToTicks(12));
    Expect(nested.writes.size() == 1 && Near(nested.writes[0].value, 4.0), "the nested sequence is evaluated at its local time");
    Expect(Evaluate(master, library, Sequence::SecondsToTicks(9)).writes.empty(), "nothing is written before the nested section");
    auto cyclic = inner;
    Binding loop{"b-loop", "Loop", "", true, {}};
    Track again2{"t-again", TrackKind::nested, "", false, {}};
    again2.sections.push_back({"s-again", 0, 100, {}, "", "master", 0});
    loop.tracks.push_back(again2);
    cyclic.bindings.push_back(loop);
    library["inner"] = cyclic;
    bool sawCycle = false;
    for (const auto& p : Validate(master, library)) sawCycle = sawCycle || p.find("cycle") != std::string::npos;
    Expect(sawCycle, "a nested cycle is rejected");
    library["inner"] = inner;

    // The player: baseline, events during play, camera, restore, hold, loop, seek without events, missing bindings.
    {
        World world;
        world.objects["crate"]["position.x"] = -5.0;
        world.objects["cam-a"];
        world.objects["cam-b"];
        Player player(shot, SequenceLibrary{}, world);
        std::vector<std::string> missing;
        Expect(player.Start(EndPolicy::restore, missing) && missing.empty(), "the player starts against a complete world");
        Expect(Near(world.objects["crate"]["position.x"], 0.0), "the first frame is applied");
        for (int i = 0; i < 301; ++i) player.Advance(1.0 / 30.0); // a little over ten seconds
        Expect(!player.Playing(), "a restoring sequence stops at its end");
        Expect(world.events.size() == 2 && world.events[0] == "b-crate:start-machine", "events fired once each during playback");
        Expect(Near(world.objects["crate"]["position.x"], -5.0), "the end policy restored the baseline");
    }
    {
        World world;
        world.objects["crate"];
        world.objects["cam-a"];
        world.objects["cam-b"];
        Player player(shot, SequenceLibrary{}, world);
        std::vector<std::string> missing;
        Expect(player.Start(EndPolicy::hold, missing), "start");
        player.Seek(Sequence::SecondsToTicks(7));
        Expect(world.events.empty(), "seeking never fires events");
        Expect(player.ActiveCamera() == "b-cam-b" && Near(world.objects["crate"]["position.x"], 14.0), "seeking applies the pose and camera at that time");
        player.Advance(5.0);
        Expect(!player.Playing() && Near(world.objects["crate"]["position.x"], 20.0, 0.01), "hold keeps the last pose");
    }
    {
        World world;
        world.objects["crate"];
        world.objects["cam-a"];
        world.objects["cam-b"];
        Player player(shot, SequenceLibrary{}, world);
        std::vector<std::string> missing;
        player.Start(EndPolicy::loop, missing);
        for (int i = 0; i < 700; ++i) player.Advance(1.0 / 30.0); // ~23 s: two full loops and part of a third
        Expect(player.Playing() && world.events.size() == 2 * 2 + 1, "a looping sequence fires its events on every pass");
    }
    {
        World world; // no crate in this world
        world.objects["cam-a"];
        world.objects["cam-b"];
        Player player(shot, SequenceLibrary{}, world);
        std::vector<std::string> missing;
        Expect(!player.Start(EndPolicy::hold, missing) && missing.size() == 1 && missing[0].find("crate") != std::string::npos,
               "a missing required target is reported by name and the sequence does not start");
        auto optional = shot;
        optional.bindings[0].required = false;
        Player lenient(optional, SequenceLibrary{}, world);
        Expect(lenient.Start(EndPolicy::hold, missing) && missing.size() == 1, "an optional missing target is reported but skipped");
        lenient.Advance(3.0);
        Expect(world.objects.count("crate") == 0, "nothing is written to a missing target");
    }

    std::printf("SequenceSmoke ok\n");
    return 0;
}
