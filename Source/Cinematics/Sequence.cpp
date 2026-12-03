#include "Sequence.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ce::cinematics
{
namespace
{
constexpr int maximumNesting = 8;

double SampleChannel(const Channel& channel, std::int64_t local)
{
    const auto& keys = channel.keys;
    if (keys.empty()) return 0.0;
    if (local <= keys.front().tick) return keys.front().value;
    if (local >= keys.back().tick) return keys.back().value;
    const auto upper = std::upper_bound(keys.begin(), keys.end(), local, [](std::int64_t t, const Key& k) { return t < k.tick; });
    const auto& b = *upper;
    const auto& a = *(upper - 1);
    switch (a.interpolation) {
        case Interpolation::step: return a.value;
        case Interpolation::linear: {
            const double u = static_cast<double>(local - a.tick) / static_cast<double>(b.tick - a.tick);
            return a.value + (b.value - a.value) * u;
        }
        case Interpolation::smooth: {
            const double span = Sequence::TicksToSeconds(b.tick - a.tick);
            const double u = static_cast<double>(local - a.tick) / static_cast<double>(b.tick - a.tick);
            const double u2 = u * u, u3 = u2 * u;
            return (2 * u3 - 3 * u2 + 1) * a.value + (u3 - 2 * u2 + u) * a.outTangent * span +
                   (-2 * u3 + 3 * u2) * b.value + (u3 - u2) * b.inTangent * span;
        }
    }
    return a.value;
}

void EvaluateInto(const Sequence& sequence, const SequenceLibrary& library, std::int64_t tick, int depth, Evaluation& out)
{
    for (const auto& binding : sequence.bindings) {
        for (const auto& track : binding.tracks) {
            if (track.muted) continue;
            if (track.kind == TrackKind::property) {
                for (const auto& section : track.sections) {
                    if (tick < section.start || tick >= section.end) continue;
                    for (const auto& channel : section.channels) {
                        PropertyWrite write{binding.id, binding.target,
                                            channel.name.empty() ? track.property : track.property + "." + channel.name,
                                            SampleChannel(channel, tick - section.start)};
                        // A later section or track overrides an earlier write of the same property.
                        const auto same = std::find_if(out.writes.begin(), out.writes.end(), [&](const PropertyWrite& w) {
                            return w.binding == write.binding && w.property == write.property; });
                        if (same != out.writes.end()) *same = std::move(write); else out.writes.push_back(std::move(write));
                    }
                }
            } else if (track.kind == TrackKind::cameraCut) {
                const Section* active = nullptr;
                for (const auto& section : track.sections)
                    if (tick >= section.start && tick < section.end && (active == nullptr || section.start >= active->start)) active = &section;
                if (active != nullptr) out.camera = active->camera;
            } else if (track.kind == TrackKind::nested && depth < maximumNesting) {
                for (const auto& section : track.sections) {
                    if (tick < section.start || tick >= section.end) continue;
                    const auto found = library.find(section.nested);
                    if (found != library.end())
                        EvaluateInto(found->second, library, tick - section.start + section.nestedOffset, depth + 1, out);
                }
            }
        }
    }
}

void CrossedInto(const Sequence& sequence, const SequenceLibrary& library, std::int64_t from, std::int64_t to, std::int64_t shift,
                 int depth, std::vector<SequenceEvent>& out)
{
    for (const auto& binding : sequence.bindings) {
        for (const auto& track : binding.tracks) {
            if (track.muted) continue;
            if (track.kind == TrackKind::event) {
                for (const auto& section : track.sections)
                    for (const auto& channel : section.channels)
                        for (const auto& key : channel.keys) {
                            const auto at = section.start + key.tick;
                            if (at >= section.end || at <= from || at > to) continue;
                            out.push_back({binding.id, key.text, at + shift});
                        }
            } else if (track.kind == TrackKind::nested && depth < maximumNesting) {
                for (const auto& section : track.sections) {
                    if (to < section.start || from >= section.end) continue;
                    const auto found = library.find(section.nested);
                    if (found == library.end()) continue;
                    // The nested sequence's time = this time - section start + offset; only the part inside the section counts.
                    const auto localFrom = std::max(from, section.start - 1) - section.start + section.nestedOffset;
                    const auto localTo = std::min(to, section.end - 1) - section.start + section.nestedOffset;
                    CrossedInto(found->second, library, localFrom, localTo, shift + section.start - section.nestedOffset, depth + 1, out);
                }
            }
        }
    }
}

bool Cyclic(const std::string& id, const SequenceLibrary& library, std::set<std::string>& stack, std::set<std::string>& done)
{
    if (stack.count(id)) return true;
    if (done.count(id)) return false;
    stack.insert(id);
    const auto found = library.find(id);
    if (found != library.end())
        for (const auto& binding : found->second.bindings)
            for (const auto& track : binding.tracks)
                for (const auto& section : track.sections)
                    if (!section.nested.empty() && Cyclic(section.nested, library, stack, done)) return true;
    stack.erase(id);
    done.insert(id);
    return false;
}

juce::var Obj(std::initializer_list<std::pair<const char*, juce::var>> fields)
{
    auto* object = new juce::DynamicObject();
    for (const auto& [name, value] : fields) object->setProperty(name, value);
    return juce::var(object);
}

juce::String ToJuce(const std::string& text) { return juce::String::fromUTF8(text.c_str()); }
std::string FromJuce(const juce::var& value) { return value.toString().toStdString(); }
} // namespace

juce::var Sequence::ToVar() const
{
    juce::Array<juce::var> bindingList;
    for (const auto& binding : bindings) {
        juce::Array<juce::var> trackList;
        for (const auto& track : binding.tracks) {
            juce::Array<juce::var> sectionList;
            for (const auto& section : track.sections) {
                juce::Array<juce::var> channelList;
                for (const auto& channel : section.channels) {
                    juce::Array<juce::var> keyList;
                    for (const auto& key : channel.keys)
                        keyList.add(Obj({{"tick", static_cast<juce::int64>(key.tick)}, {"value", key.value},
                                         {"interp", static_cast<int>(key.interpolation)}, {"in", key.inTangent}, {"out", key.outTangent},
                                         {"text", ToJuce(key.text)}}));
                    channelList.add(Obj({{"name", ToJuce(channel.name)}, {"keys", keyList}}));
                }
                sectionList.add(Obj({{"id", ToJuce(section.id)}, {"start", static_cast<juce::int64>(section.start)},
                                     {"end", static_cast<juce::int64>(section.end)}, {"camera", ToJuce(section.camera)},
                                     {"nested", ToJuce(section.nested)}, {"nestedOffset", static_cast<juce::int64>(section.nestedOffset)},
                                     {"channels", channelList}}));
            }
            trackList.add(Obj({{"id", ToJuce(track.id)}, {"kind", static_cast<int>(track.kind)}, {"property", ToJuce(track.property)},
                               {"muted", track.muted}, {"sections", sectionList}}));
        }
        bindingList.add(Obj({{"id", ToJuce(binding.id)}, {"name", ToJuce(binding.name)}, {"target", ToJuce(binding.target)},
                             {"required", binding.required}, {"tracks", trackList}}));
    }
    return Obj({{"kind", "creation.sequence"}, {"version", version}, {"id", ToJuce(id)}, {"name", ToJuce(name)},
                {"rateNumerator", frameRate.numerator}, {"rateDenominator", frameRate.denominator},
                {"length", static_cast<juce::int64>(length)}, {"bindings", bindingList}});
}

bool Sequence::FromVar(const juce::var& d, Sequence& out, juce::String& error)
{
    if (!d.isObject() || d["kind"].toString() != "creation.sequence") { error = "Not a sequence document."; return false; }
    const int version = d["version"];
    if (version < 1 || version > sequenceVersion) { error = "Unsupported sequence version " + juce::String(version) + "."; return false; }
    Sequence s;
    s.version = sequenceVersion; // version 1 is the only one so far; a migration for an older document would run here
    s.id = FromJuce(d["id"]);
    s.name = FromJuce(d["name"]);
    s.frameRate = {static_cast<int>(d["rateNumerator"]), static_cast<int>(d["rateDenominator"])};
    s.length = static_cast<std::int64_t>(static_cast<juce::int64>(d["length"]));
    const auto* bindings = d["bindings"].getArray();
    if (bindings == nullptr) { error = "The sequence has no bindings list."; return false; }
    for (const auto& b : *bindings) {
        Binding binding;
        binding.id = FromJuce(b["id"]); binding.name = FromJuce(b["name"]); binding.target = FromJuce(b["target"]);
        binding.required = static_cast<bool>(b["required"]);
        if (const auto* tracks = b["tracks"].getArray())
            for (const auto& t : *tracks) {
                Track track;
                track.id = FromJuce(t["id"]); track.property = FromJuce(t["property"]);
                const int kind = t["kind"];
                if (kind < 0 || kind > 3) { error = "Unknown track kind."; return false; }
                track.kind = static_cast<TrackKind>(kind);
                track.muted = static_cast<bool>(t["muted"]);
                if (const auto* sections = t["sections"].getArray())
                    for (const auto& sec : *sections) {
                        Section section;
                        section.id = FromJuce(sec["id"]);
                        section.start = static_cast<juce::int64>(sec["start"]); section.end = static_cast<juce::int64>(sec["end"]);
                        section.camera = FromJuce(sec["camera"]); section.nested = FromJuce(sec["nested"]);
                        section.nestedOffset = static_cast<juce::int64>(sec["nestedOffset"]);
                        if (const auto* channels = sec["channels"].getArray())
                            for (const auto& c : *channels) {
                                Channel channel;
                                channel.name = FromJuce(c["name"]);
                                if (const auto* keys = c["keys"].getArray())
                                    for (const auto& k : *keys) {
                                        Key key;
                                        key.tick = static_cast<juce::int64>(k["tick"]); key.value = k["value"];
                                        const int interp = k["interp"];
                                        if (interp < 0 || interp > 2) { error = "Unknown interpolation."; return false; }
                                        key.interpolation = static_cast<Interpolation>(interp);
                                        key.inTangent = k["in"]; key.outTangent = k["out"]; key.text = FromJuce(k["text"]);
                                        channel.keys.push_back(std::move(key));
                                    }
                                section.channels.push_back(std::move(channel));
                            }
                        track.sections.push_back(std::move(section));
                    }
                binding.tracks.push_back(std::move(track));
            }
        s.bindings.push_back(std::move(binding));
    }
    out = std::move(s);
    return true;
}

std::vector<std::string> Validate(const Sequence& sequence, const SequenceLibrary& library)
{
    std::vector<std::string> problems;
    if (sequence.id.empty()) problems.push_back("The sequence has no id.");
    if (sequence.frameRate.denominator <= 0 || sequence.frameRate.numerator <= 0) problems.push_back("The frame rate is not a positive rational.");
    if (sequence.length < 0) problems.push_back("The sequence length is negative.");
    std::set<std::string> ids, bindingIds;
    for (const auto& binding : sequence.bindings) bindingIds.insert(binding.id);
    const auto unique = [&](const std::string& id, const char* what) {
        if (id.empty() || !ids.insert(id).second) problems.push_back(std::string("The ") + what + " id '" + id + "' is empty or duplicated.");
    };
    for (const auto& binding : sequence.bindings) {
        unique(binding.id, "binding");
        for (const auto& track : binding.tracks) {
            unique(track.id, "track");
            for (const auto& section : track.sections) {
                unique(section.id, "section");
                if (section.end <= section.start) problems.push_back("Section " + section.id + " ends before it starts.");
                if (track.kind == TrackKind::cameraCut && !bindingIds.count(section.camera))
                    problems.push_back("Camera cut " + section.id + " names the missing binding '" + section.camera + "'.");
                if (track.kind == TrackKind::nested && library.find(section.nested) == library.end())
                    problems.push_back("Nested section " + section.id + " names the missing sequence '" + section.nested + "'.");
                for (const auto& channel : section.channels)
                    for (std::size_t i = 1; i < channel.keys.size(); ++i)
                        if (channel.keys[i].tick <= channel.keys[i - 1].tick)
                            problems.push_back("Channel '" + channel.name + "' in section " + section.id + " has keys out of order.");
            }
        }
    }
    SequenceLibrary withSelf = library;
    withSelf[sequence.id] = sequence;
    std::set<std::string> stack, done;
    if (Cyclic(sequence.id, withSelf, stack, done)) problems.push_back("Nested sequences form a cycle.");
    return problems;
}

Evaluation Evaluate(const Sequence& sequence, const SequenceLibrary& library, std::int64_t tick)
{
    Evaluation result;
    EvaluateInto(sequence, library, tick, 0, result);
    return result;
}

std::vector<SequenceEvent> EventsCrossed(const Sequence& sequence, const SequenceLibrary& library, std::int64_t from, std::int64_t to)
{
    std::vector<SequenceEvent> events;
    if (to > from) CrossedInto(sequence, library, from, to, 0, 0, events);
    std::stable_sort(events.begin(), events.end(), [](const SequenceEvent& a, const SequenceEvent& b) { return a.tick < b.tick; });
    return events;
}

Player::Player(Sequence sequence, SequenceLibrary library, Applier& applier)
    : sequence_(std::move(sequence)), library_(std::move(library)), applier_(applier) {}

bool Player::Start(EndPolicy policy, std::vector<std::string>& missing)
{
    missing.clear();
    resolved_.clear();
    baseline_.clear();
    bool ok = true;
    const auto resolveAll = [&](const Sequence& s) {
        for (const auto& binding : s.bindings) {
            if (binding.target.empty() || resolved_.count(binding.target)) continue;
            const bool found = applier_.Resolve(binding.target);
            resolved_[binding.target] = found;
            if (!found) {
                missing.push_back(binding.id + ": " + binding.target);
                if (binding.required) ok = false;
            }
        }
    };
    resolveAll(sequence_);
    for (const auto& [id, nested] : library_) { (void)id; resolveAll(nested); }
    if (!ok) return false;
    policy_ = policy;
    tick_ = 0;
    carry_ = 0.0;
    camera_.clear();
    playing_ = true;
    paused_ = false;
    Apply(0);
    return true;
}

void Player::Apply(std::int64_t tick)
{
    const auto evaluation = Evaluate(sequence_, library_, tick);
    camera_ = evaluation.camera;
    cameraTarget_.clear();
    const auto collect = [&](const Sequence& s) {
        for (const auto& binding : s.bindings) if (binding.id == camera_) cameraTarget_ = binding.target;
    };
    collect(sequence_);
    if (cameraTarget_.empty()) for (const auto& [id, nested] : library_) { (void)id; collect(nested); }
    for (const auto& write : evaluation.writes) {
        if (write.target.empty()) continue;
        const auto resolved = resolved_.find(write.target);
        if (resolved == resolved_.end() || !resolved->second) continue; // an optional, missing target is skipped
        const auto key = std::make_pair(write.target, write.property);
        if (!baseline_.count(key)) {
            double before = 0.0;
            if (applier_.Read(write.target, write.property, before)) baseline_[key] = before;
        }
        applier_.Write(write.target, write.property, write.value);
    }
}

void Player::Seek(std::int64_t tick)
{
    if (!playing_) return;
    tick_ = std::clamp<std::int64_t>(tick, 0, std::max<std::int64_t>(sequence_.length - 1, 0));
    carry_ = 0.0;
    Apply(tick_);
}

bool Player::Advance(double seconds)
{
    if (!playing_) return false;
    if (paused_ || !(seconds > 0.0)) return true;
    carry_ += seconds * static_cast<double>(ticksPerSecond);
    const auto whole = static_cast<std::int64_t>(carry_);
    carry_ -= static_cast<double>(whole);
    if (whole <= 0) return true;
    const auto target = tick_ + whole;
    const auto fire = [&](const std::vector<SequenceEvent>& events) { for (const auto& e : events) applier_.Event(e.binding, e.name); };
    if (target >= sequence_.length && sequence_.length > 0) {
        fire(EventsCrossed(sequence_, library_, tick_, sequence_.length));
        if (policy_ == EndPolicy::loop) {
            tick_ = target % sequence_.length;
            fire(EventsCrossed(sequence_, library_, -1, tick_));
            Apply(tick_);
            return true;
        }
        Apply(sequence_.length - 1);
        tick_ = sequence_.length;
        Stop();
        return false;
    }
    fire(EventsCrossed(sequence_, library_, tick_, target));
    tick_ = target;
    Apply(tick_);
    return true;
}

void Player::Stop()
{
    if (!playing_) return;
    if (policy_ == EndPolicy::restore)
        for (const auto& [key, value] : baseline_) applier_.Write(key.first, key.second, value);
    baseline_.clear();
    camera_.clear();
    cameraTarget_.clear();
    playing_ = false;
}
} // namespace ce::cinematics
