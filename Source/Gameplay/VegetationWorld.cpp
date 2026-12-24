#include "Gameplay/VegetationWorld.h"

#include <algorithm>
#include <cstring>

namespace ce::gameplay
{
namespace
{
std::uint64_t Mix(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}
std::uint64_t Bits(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}
juce::String Hex(std::uint64_t value) { return juce::String::toHexString(static_cast<juce::int64>(value)).paddedLeft('0', 16); }
std::optional<std::uint64_t> ParseHex(const juce::String& text)
{
    if (text.isEmpty() || text.length() > 16 || !text.containsOnly("0123456789abcdefABCDEF")) return {};
    return static_cast<std::uint64_t>(text.getHexValue64());
}
}

std::uint64_t VegetationFingerprint(const render::VegetationSettings& s)
{
    std::uint64_t h = 0x7665676574617469ull;
    const auto add = [&h](std::uint64_t v) { h = Mix(h ^ v); };
    add(static_cast<std::uint64_t>(std::clamp(s.count, 0, 20000)));
    add(static_cast<std::uint32_t>(s.seed));
    add(Bits(s.sizeX));
    add(Bits(s.sizeZ));
    add(Bits(s.minScale));
    add(Bits(s.maxScale));
    add(s.randomYaw ? 1u : 0u);
    return h;
}

bool VegetationWorld::Declare(const juce::String& entity, std::uint64_t fingerprint, std::uint32_t count)
{
    const auto found = fields_.find(entity);
    if (found == fields_.end() && fields_.size() >= maximumVegetationEntities) return false;
    auto& field = fields_[entity];
    if (field.declared || !field.states.empty() || field.fingerprint != 0) {
        if (field.fingerprint != fingerprint || field.count != count) {
            if (!field.states.empty()) {
                dropped_ += field.states.size();
                total_ -= field.states.size();
                field.states.clear();
                field.log.clear();
                ++field.revision;
                field.logFloor = field.revision;
                dirty_.insert(entity);
            }
        }
    }
    field.fingerprint = fingerprint;
    field.count = count;
    field.declared = true;
    return true;
}

bool VegetationWorld::Declared(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found != fields_.end() && found->second.declared;
}

std::uint32_t VegetationWorld::Count(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found == fields_.end() ? 0 : found->second.count;
}

void VegetationWorld::Forget(const juce::String& entity)
{
    const auto found = fields_.find(entity);
    if (found == fields_.end()) return;
    total_ -= found->second.states.size();
    fields_.erase(found);
    dirty_.insert(entity);
}

std::uint8_t VegetationWorld::State(const juce::String& entity, std::uint32_t index) const
{
    const auto found = fields_.find(entity);
    if (found == fields_.end()) return 0;
    const auto state = found->second.states.find(index);
    return state == found->second.states.end() ? std::uint8_t{0} : state->second;
}

VegetationWorld::Result VegetationWorld::Set(const juce::String& entity, std::uint32_t index, std::uint8_t state)
{
    const auto found = fields_.find(entity);
    if (found == fields_.end() || !found->second.declared || index >= found->second.count) { ++refused_; return Result::refused; }
    auto& field = found->second;
    const auto existing = field.states.find(index);
    const std::uint8_t current = existing == field.states.end() ? std::uint8_t{0} : existing->second;
    if (current == state) return Result::unchanged;
    if (current == 0) {
        if (field.states.size() >= maximumModifiedPerEntity || total_ >= maximumModifiedInWorld) { ++refused_; return Result::refused; }
        field.states.emplace(index, state);
        ++total_;
    } else if (state == 0) {
        field.states.erase(existing);
        --total_;
    } else existing->second = state;
    ++field.revision;
    field.log.push_back({field.revision, {index, state}});
    while (field.log.size() > vegetationChangeLog) {
        field.logFloor = field.log.front().first;
        field.log.pop_front();
    }
    dirty_.insert(entity);
    return Result::changed;
}

std::size_t VegetationWorld::Modified(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found == fields_.end() ? 0 : found->second.states.size();
}

std::size_t VegetationWorld::LogSize(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found == fields_.end() ? 0 : found->second.log.size();
}

std::uint64_t VegetationWorld::Revision(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found == fields_.end() ? 0 : found->second.revision;
}

std::uint64_t VegetationWorld::Fingerprint(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    return found == fields_.end() ? 0 : found->second.fingerprint;
}

std::vector<juce::String> VegetationWorld::Entities() const
{
    std::vector<juce::String> result;
    for (const auto& [id, field] : fields_) result.push_back(id);
    return result;
}

std::vector<std::pair<std::uint32_t, std::uint8_t>> VegetationWorld::Entries(const juce::String& entity) const
{
    std::vector<std::pair<std::uint32_t, std::uint8_t>> result;
    if (const auto found = fields_.find(entity); found != fields_.end())
        result.assign(found->second.states.begin(), found->second.states.end());
    std::sort(result.begin(), result.end());
    return result;
}

std::optional<VegetationDelta> VegetationWorld::Since(const juce::String& entity, std::uint64_t revision) const
{
    const auto found = fields_.find(entity);
    if (found == fields_.end()) return {};
    const auto& field = found->second;
    if (revision == field.revision) return {};
    VegetationDelta delta;
    delta.entity = entity;
    delta.fingerprint = field.fingerprint;
    delta.count = field.count;
    delta.revision = field.revision;
    if (revision > field.revision || revision < field.logFloor) {
        delta.full = true;
        delta.changes.assign(field.states.begin(), field.states.end());
        std::sort(delta.changes.begin(), delta.changes.end());
    } else {
        // Later changes to the same copy win, so a copy changed twice is sent once with its newest state.
        std::map<std::uint32_t, std::uint8_t> latest;
        for (const auto& [at, change] : field.log)
            if (at > revision) latest[change.first] = change.second;
        delta.changes.assign(latest.begin(), latest.end());
    }
    return delta;
}

bool VegetationWorld::Apply(const VegetationDelta& delta)
{
    if (delta.entity.isEmpty() || delta.count > maximumModifiedPerEntity) return false;
    if (fields_.find(delta.entity) == fields_.end() && fields_.size() >= maximumVegetationEntities) return false;
    for (const auto& [index, state] : delta.changes)
        if (index >= delta.count || state == 0) {
            // A zero state in a partial delta means "intact again"; only a full one may not carry it.
            if (index >= delta.count || delta.full) return false;
        }
    auto& field = fields_[delta.entity];
    if (delta.full || field.fingerprint != delta.fingerprint || field.count != delta.count) {
        total_ -= field.states.size();
        field.states.clear();
    }
    for (const auto& [index, state] : delta.changes) {
        const auto existing = field.states.find(index);
        if (state == 0) {
            if (existing != field.states.end()) { field.states.erase(existing); --total_; }
            continue;
        }
        if (existing != field.states.end()) { existing->second = state; continue; }
        if (field.states.size() >= maximumModifiedPerEntity || total_ >= maximumModifiedInWorld) return false;
        field.states.emplace(index, state);
        ++total_;
    }
    field.fingerprint = delta.fingerprint;
    field.count = delta.count;
    field.declared = true;
    field.revision = delta.revision;
    return true;
}

juce::var VegetationWorld::Document(const juce::String& entity) const
{
    const auto found = fields_.find(entity);
    if (found == fields_.end() || found->second.states.empty()) return {};
    const auto entries = Entries(entity);
    juce::String text;
    text.preallocateBytes(entries.size() * 8);
    for (const auto& [index, state] : entries) text << juce::String(index) << ':' << juce::String(static_cast<int>(state)) << ',';
    auto* object = new juce::DynamicObject();
    object->setProperty("fingerprint", Hex(found->second.fingerprint));
    object->setProperty("count", static_cast<int>(found->second.count));
    object->setProperty("states", text);
    return juce::var(object);
}

bool VegetationWorld::Load(const juce::String& entity, const juce::var& document, juce::String& error)
{
    const auto fingerprint = ParseHex(document["fingerprint"].toString());
    const auto count = static_cast<int>(document["count"]);
    if (!fingerprint || count < 1 || static_cast<std::size_t>(count) > maximumModifiedPerEntity) { error = "Malformed vegetation document."; return false; }
    if (fields_.find(entity) == fields_.end() && fields_.size() >= maximumVegetationEntities) { error = "Too many vegetation entities."; return false; }
    std::unordered_map<std::uint32_t, std::uint8_t> states;
    const auto text = document["states"].toString();
    for (int at = 0; at < text.length();) {
        auto comma = text.indexOfChar(at, ',');
        if (comma < 0) comma = text.length();
        const auto item = text.substring(at, comma);
        at = comma + 1;
        if (item.isEmpty()) continue;
        const auto colon = item.indexOfChar(':');
        if (colon <= 0) { error = "Malformed vegetation state."; return false; }
        const auto index = item.substring(0, colon), state = item.substring(colon + 1);
        if (!index.containsOnly("0123456789") || !state.containsOnly("0123456789") || index.length() > 6 || state.length() > 3) { error = "Malformed vegetation state."; return false; }
        const auto i = index.getIntValue(), s = state.getIntValue();
        if (i >= count || s < 1 || s > 255 || states.size() >= maximumModifiedPerEntity) { error = "Vegetation state out of range."; return false; }
        states[static_cast<std::uint32_t>(i)] = static_cast<std::uint8_t>(s);
    }
    if (total_ - (fields_.count(entity) ? fields_[entity].states.size() : 0) + states.size() > maximumModifiedInWorld) { error = "Vegetation limit reached."; return false; }
    auto& field = fields_[entity];
    total_ = total_ - field.states.size() + states.size();
    field.states = std::move(states);
    field.fingerprint = *fingerprint;
    field.count = static_cast<std::uint32_t>(count);
    field.declared = false;
    field.log.clear();
    field.revision = 1;
    field.logFloor = 1;
    return true;
}

std::set<juce::String> VegetationWorld::TakeDirty()
{
    return std::exchange(dirty_, {});
}

std::vector<juce::var> VegetationWorld::ToWire(const VegetationDelta& delta)
{
    std::vector<juce::var> pieces;
    std::size_t at = 0;
    bool first = true;
    do {
        const auto end = std::min(delta.changes.size(), at + vegetationChangesPerMessage);
        juce::Array<juce::var> flat;
        for (auto i = at; i < end; ++i) { flat.add(static_cast<int>(delta.changes[i].first)); flat.add(static_cast<int>(delta.changes[i].second)); }
        auto* object = new juce::DynamicObject();
        object->setProperty("entity", delta.entity);
        object->setProperty("fingerprint", Hex(delta.fingerprint));
        object->setProperty("count", static_cast<int>(delta.count));
        object->setProperty("revision", static_cast<juce::int64>(delta.revision));
        object->setProperty("full", delta.full && first);   // later pieces of a full delta add to what the first replaced
        object->setProperty("changes", flat);
        pieces.emplace_back(object);
        first = false;
        at = end;
    } while (at < delta.changes.size());
    return pieces;
}

std::optional<VegetationDelta> VegetationWorld::FromWire(const juce::var& wire)
{
    VegetationDelta delta;
    delta.entity = wire["entity"].toString();
    const auto fingerprint = ParseHex(wire["fingerprint"].toString());
    const auto count = wire["count"], revision = wire["revision"], full = wire["full"], changes = wire["changes"];
    if (delta.entity.isEmpty() || delta.entity.length() > 200 || !fingerprint || !count.isInt() || !full.isBool() || !changes.isArray()
        || !(revision.isInt() || revision.isInt64()) || static_cast<int>(count) < 1 || static_cast<std::size_t>(static_cast<int>(count)) > maximumModifiedPerEntity)
        return {};
    const auto* flat = changes.getArray();
    if (flat->size() % 2 != 0 || flat->size() > vegetationChangesPerMessage * 2) return {};
    delta.fingerprint = *fingerprint;
    delta.count = static_cast<std::uint32_t>(static_cast<int>(count));
    delta.revision = static_cast<std::uint64_t>(static_cast<juce::int64>(revision));
    delta.full = static_cast<bool>(full);
    for (int i = 0; i < flat->size(); i += 2) {
        const auto& index = flat->getReference(i);
        const auto& state = flat->getReference(i + 1);
        if (!index.isInt() || !state.isInt()) return {};
        const int ix = index, st = state;
        if (ix < 0 || st < 0 || st > 255) return {};
        delta.changes.emplace_back(static_cast<std::uint32_t>(ix), static_cast<std::uint8_t>(st));
    }
    return delta;
}

std::uint64_t VegetationWorld::ChangeToken() const
{
    std::uint64_t token = fields_.size() * 0x9e3779b97f4a7c15ull;
    for (const auto& [id, field] : fields_) token += field.revision + field.states.size() * 31;
    return token;
}

std::map<juce::String, std::shared_ptr<const render::VegetationStates>> VegetationWorld::Snapshot() const
{
    std::map<juce::String, std::shared_ptr<const render::VegetationStates>> result;
    for (const auto& [id, field] : fields_)
        if (!field.states.empty()) {
            auto states = std::make_shared<render::VegetationStates>();
            states->insert(field.states.begin(), field.states.end());
            result.emplace(id, std::move(states));
        }
    return result;
}

void VegetationWorld::Clear()
{
    fields_.clear();
    dirty_.clear();
    total_ = 0;
}
} // namespace ce::gameplay
