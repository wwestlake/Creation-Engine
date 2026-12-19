#include "Items/ItemSystem.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ce::items
{
namespace
{
juce::String Text(const juce::var& object, const char* name) { return object.getProperty(name, {}).toString(); }

double Number(const juce::var& object, const char* name, double fallback)
{
    const auto value = object.getProperty(name, {});
    return value.isDouble() || value.isInt() || value.isInt64() ? static_cast<double>(value) : fallback;
}

juce::StringArray Tags(const juce::var& value)
{
    juce::StringArray tags;
    if (const auto* list = value.getArray())
        for (const auto& tag : *list)
            if (tag.isString() && tag.toString().isNotEmpty()) tags.addIfNotAlreadyThere(tag.toString());
    return tags;
}

juce::var TagList(const juce::StringArray& tags)
{
    juce::Array<juce::var> list;
    for (const auto& tag : tags) list.add(tag);
    return list;
}

bool ValidName(const juce::String& name)
{
    return name.isNotEmpty() && name.length() <= 64 && name.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
}

Rules ParseRules(const juce::var& json, int defaultEntries)
{
    Rules rules;
    rules.maxEntries = static_cast<int>(Number(json, "maxEntries", defaultEntries));
    rules.maxMass = Number(json, "maxMass", -1.0);
    rules.maxVolume = Number(json, "maxVolume", -1.0);
    rules.acceptAny = Tags(json.getProperty("accept", {}));
    rules.requireAll = Tags(json.getProperty("require", {}));
    rules.reject = Tags(json.getProperty("reject", {}));
    rules.acceptContainers = static_cast<bool>(json.getProperty("acceptContainers", true));
    return rules;
}

juce::var RulesJson(const Rules& rules)
{
    auto* object = new juce::DynamicObject();
    if (rules.maxEntries >= 0) object->setProperty("maxEntries", rules.maxEntries);
    if (rules.maxMass >= 0) object->setProperty("maxMass", rules.maxMass);
    if (rules.maxVolume >= 0) object->setProperty("maxVolume", rules.maxVolume);
    if (!rules.acceptAny.isEmpty()) object->setProperty("accept", TagList(rules.acceptAny));
    if (!rules.requireAll.isEmpty()) object->setProperty("require", TagList(rules.requireAll));
    if (!rules.reject.isEmpty()) object->setProperty("reject", TagList(rules.reject));
    if (!rules.acceptContainers) object->setProperty("acceptContainers", false);
    return object;
}

ItemId ParseItemContainer(const juce::String& container)
{
    return container.startsWith("item:") ? container.substring(5).getLargeIntValue() : 0;
}

bool Positive(double value) { return std::isfinite(value) && value >= 0.0; }

std::array<float, 3> Triple(const juce::var& value, std::array<float, 3> fallback = {})
{
    const auto* list = value.getArray();
    if (list == nullptr || list->size() != 3) return fallback;
    std::array<float, 3> out{};
    for (int i = 0; i < 3; ++i) {
        const auto& v = list->getReference(i);
        if (!(v.isDouble() || v.isInt() || v.isInt64()) || !std::isfinite(static_cast<double>(v))) return fallback;
        out[static_cast<std::size_t>(i)] = static_cast<float>(static_cast<double>(v));
    }
    return out;
}

juce::var TripleJson(const std::array<float, 3>& v) { return juce::Array<juce::var>{ v[0], v[1], v[2] }; }

Socket MakeSocket(const char* name, const char* joint, Socket::Frame frame, std::array<float, 3> offset,
                  std::array<float, 3> estimate, float reach = 0.15f, std::array<float, 3> reachOffset = {}, int hand = -1)
{
    Socket s;
    s.name = name;
    s.joint = joint;
    s.frame = frame;
    s.offset = offset;
    s.estimate = estimate;
    s.reach = reach;
    s.reachOffset = reachOffset;
    s.hand = hand;
    return s;
}
} // namespace

Offset ParseOffset(const juce::var& json)
{
    Offset o;
    if (!json.isObject()) return o;
    o.position = Triple(json.getProperty("position", {}));
    o.rotation = Triple(json.getProperty("rotation", {}));
    return o;
}

// ---- Sockets ----------------------------------------------------------------------------------------------------

const std::map<juce::String, Socket>& ItemWorld::DefaultSockets()
{
    // The standard humanoid rig's joints (pelvis, spine_03, thigh_l/r, hand_l/r, head). Body frame: +X the character's
    // right, +Y up, -Z ahead. Estimates are for the stock body (about 1.8 m) and only place equipment on the server.
    using F = Socket::Frame;
    static const std::map<juce::String, Socket> defaults = [] {
        std::map<juce::String, Socket> m;
        const auto add = [&](Socket s) { m[s.name] = std::move(s); };
        add(MakeSocket("hand_l", "hand_l", F::hand, {}, { -0.25f, 1.0f, -0.25f }, 0.0f));
        add(MakeSocket("hand_r", "hand_r", F::hand, {}, { 0.25f, 1.0f, -0.25f }, 0.0f));
        add(MakeSocket("hip_l", "pelvis", F::body, { -0.19f, -0.06f, 0.0f }, { -0.19f, 0.92f, 0.0f }));
        add(MakeSocket("hip_r", "pelvis", F::body, { 0.19f, -0.06f, 0.0f }, { 0.19f, 0.92f, 0.0f }));
        add(MakeSocket("belt_front", "pelvis", F::body, { 0.0f, 0.0f, -0.14f }, { 0.0f, 0.98f, -0.14f }));
        add(MakeSocket("belt_back", "pelvis", F::body, { 0.0f, 0.02f, 0.15f }, { 0.0f, 1.0f, 0.15f }));
        add(MakeSocket("thigh_l", "thigh_l", F::body, { -0.06f, -0.2f, -0.05f }, { -0.15f, 0.75f, -0.05f }));
        add(MakeSocket("thigh_r", "thigh_r", F::body, { 0.06f, -0.2f, -0.05f }, { 0.15f, 0.75f, -0.05f }));
        add(MakeSocket("chest", "spine_03", F::body, { 0.0f, 0.0f, -0.15f }, { 0.0f, 1.35f, -0.15f }));
        // A pack sits on the back; the hand reaches for it over the shoulder.
        add(MakeSocket("back", "spine_03", F::body, { 0.0f, -0.08f, 0.2f }, { 0.0f, 1.27f, 0.2f }, 0.2f, { 0.0f, 0.25f, -0.05f }));
        add(MakeSocket("shoulder_l", "spine_03", F::body, { -0.14f, 0.15f, 0.16f }, { -0.14f, 1.5f, 0.16f }));
        add(MakeSocket("shoulder_r", "spine_03", F::body, { 0.14f, 0.15f, 0.16f }, { 0.14f, 1.5f, 0.16f }));
        // Wrist items are worked by the other hand.
        add(MakeSocket("wrist_l", "hand_l", F::hand, { 0.0f, 0.03f, 0.07f }, { -0.25f, 1.02f, -0.18f }, 0.12f, {}, 1));
        add(MakeSocket("wrist_r", "hand_r", F::hand, { 0.0f, 0.03f, 0.07f }, { 0.25f, 1.02f, -0.18f }, 0.12f, {}, 0));
        add(MakeSocket("head", "head", F::body, { 0.0f, 0.12f, 0.0f }, { 0.0f, 1.76f, 0.0f }, 0.0f));
        return m;
    }();
    return defaults;
}

bool ItemWorld::DefineSocket(const juce::var& json, juce::String& error)
{
    if (const auto* list = json.getArray()) {
        for (const auto& entry : *list)
            if (!DefineSocket(entry, error)) return false;
        return true;
    }
    if (!json.isObject()) { error = "a socket is an object"; return false; }
    Socket s;
    s.name = Text(json, "name");
    if (!ValidName(s.name)) { error = "socket name '" + s.name + "' is not a valid name"; return false; }
    const auto* base = FindSocket(s.name);
    if (base != nullptr) s = *base;
    if (json.hasProperty("joint")) s.joint = Text(json, "joint");
    if (s.joint.isEmpty()) { error = "socket '" + s.name + "' needs a joint"; return false; }
    if (json.hasProperty("frame")) {
        const auto frame = Text(json, "frame");
        if (frame != "body" && frame != "hand") { error = "socket '" + s.name + "' frame is body or hand"; return false; }
        s.frame = frame == "hand" ? Socket::Frame::hand : Socket::Frame::body;
    }
    s.offset = Triple(json.getProperty("offset", {}), s.offset);
    s.rotation = Triple(json.getProperty("rotation", {}), s.rotation);
    s.estimate = Triple(json.getProperty("estimate", {}), s.estimate);
    s.reachOffset = Triple(json.getProperty("reachOffset", {}), s.reachOffset);
    s.reach = static_cast<float>(Number(json, "reach", s.reach));
    s.hand = static_cast<int>(Number(json, "hand", s.hand));
    if (!std::isfinite(s.reach) || s.reach < 0.0f || s.reach > 1.0f) { error = "socket '" + s.name + "' reach is 0..1 m"; return false; }
    if (s.hand < -1 || s.hand > 1) { error = "socket '" + s.name + "' hand is -1, 0 or 1"; return false; }
    if (sockets_.size() >= 128 && !sockets_.contains(s.name)) { error = "too many sockets"; return false; }
    sockets_[s.name] = std::move(s);
    ++socketsRevision_;
    ++revision_;
    return true;
}

const Socket* ItemWorld::FindSocket(const juce::String& name) const
{
    if (const auto found = sockets_.find(name); found != sockets_.end()) return &found->second;
    const auto& defaults = DefaultSockets();
    const auto found = defaults.find(name);
    return found == defaults.end() ? nullptr : &found->second;
}

juce::var ItemWorld::SocketJson(const Socket& s)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("name", s.name);
    o->setProperty("joint", s.joint);
    o->setProperty("frame", s.frame == Socket::Frame::hand ? "hand" : "body");
    o->setProperty("offset", TripleJson(s.offset));
    o->setProperty("rotation", TripleJson(s.rotation));
    o->setProperty("estimate", TripleJson(s.estimate));
    o->setProperty("reachOffset", TripleJson(s.reachOffset));
    o->setProperty("reach", s.reach);
    o->setProperty("hand", s.hand);
    return o;
}

juce::var ItemWorld::GameSocketsJson() const
{
    juce::Array<juce::var> list;
    for (const auto& [name, socket] : sockets_) list.add(SocketJson(socket));
    return list;
}

// ---- Definitions ------------------------------------------------------------------------------------------------

std::optional<ContainerSpec> ItemWorld::ParseSpec(const juce::var& json, juce::String& error)
{
    if (!json.isObject()) { error = "a container spec is an object"; return std::nullopt; }
    ContainerSpec spec;
    spec.storage = static_cast<bool>(json.getProperty("storage", true));
    spec.storageRules = ParseRules(json.getProperty("rules", {}), -1);
    spec.totalMass = Number(json, "totalMass", -1.0);
    if (const auto* slots = json.getProperty("slots", {}).getArray()) {
        for (const auto& entry : *slots) {
            Slot slot;
            slot.name = Text(entry, "name");
            slot.kind = Text(entry, "kind");
            slot.role = entry.hasProperty("role") ? Text(entry, "role") : juce::String("stored");
            slot.socket = Text(entry, "socket");
            slot.rules = ParseRules(entry.getProperty("rules", {}), 1);
            slot.quick = static_cast<int>(Number(entry, "quick", 0));
            if (slot.quick < 0 || slot.quick > 9) { error = "slot '" + slot.name + "' quick key is 0..9"; return std::nullopt; }
            if (!ValidName(slot.name)) { error = "slot name '" + slot.name + "' is not a valid name"; return std::nullopt; }
            if (slot.role != "stored" && slot.role != "equipped" && slot.role != "held") {
                error = "slot '" + slot.name + "' role must be stored, equipped or held"; return std::nullopt;
            }
            if (std::any_of(spec.slots.begin(), spec.slots.end(), [&](const Slot& s) { return s.name == slot.name; })) {
                error = "slot '" + slot.name + "' is named twice"; return std::nullopt;
            }
            spec.slots.push_back(std::move(slot));
        }
    }
    if (!spec.storage && spec.slots.empty()) { error = "a container needs storage or slots"; return std::nullopt; }
    return spec;
}

juce::var ItemWorld::SpecJson(const ContainerSpec& spec)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("storage", spec.storage);
    object->setProperty("rules", RulesJson(spec.storageRules));
    if (spec.totalMass >= 0) object->setProperty("totalMass", spec.totalMass);
    juce::Array<juce::var> slots;
    for (const auto& slot : spec.slots) {
        auto* s = new juce::DynamicObject();
        s->setProperty("name", slot.name);
        if (slot.kind.isNotEmpty()) s->setProperty("kind", slot.kind);
        s->setProperty("role", slot.role);
        if (slot.socket.isNotEmpty()) s->setProperty("socket", slot.socket);
        s->setProperty("rules", RulesJson(slot.rules));
        if (slot.quick > 0) s->setProperty("quick", slot.quick);
        slots.add(s);
    }
    object->setProperty("slots", slots);
    return object;
}

bool ItemWorld::Define(const juce::var& json, juce::String& error)
{
    Definition d;
    d.id = Text(json, "id");
    if (!ValidName(d.id)) { error = "item id '" + d.id + "' is not a valid name"; return false; }
    d.name = json.hasProperty("name") ? Text(json, "name") : d.id;
    d.category = Text(json, "category");
    d.description = Text(json, "description");
    d.icon = Text(json, "icon");
    d.tags = Tags(json.getProperty("tags", {}));
    d.maxStack = static_cast<int>(Number(json, "maxStack", 1));
    d.mass = Number(json, "mass", 0.0);
    d.volume = Number(json, "volume", 0.0);
    d.object = Text(json, "object");
    d.durability = Number(json, "durability", 0.0);
    d.fits = Tags(json.getProperty("fits", {}));
    d.socket = Text(json, "socket");
    d.grip = json.getProperty("grip", {});
    d.stow = json.getProperty("stow", {});
    d.properties = json.getProperty("properties", {});
    d.behaviors = json.getProperty("behaviors", {});
    d.garment = json.getProperty("garment", {});
    if (!d.garment.isVoid()) {
        const auto* layers = d.garment.getProperty("layers", {}).getArray();
        if (!d.garment.isObject() || layers == nullptr || layers->isEmpty() || layers->size() > 8) {
            error = d.id + ": garment is {\"layers\": [1 to 8 layers]}";
            return false;
        }
    }
    if (json.hasProperty("container")) {
        auto spec = ParseSpec(json.getProperty("container", {}), error);
        if (!spec) { error = d.id + ": " + error; return false; }
        d.container = std::move(spec);
    }
    if (d.maxStack < 1 || (d.container && d.maxStack != 1)) { error = d.id + ": maxStack must be 1 or more, and 1 for a container"; return false; }
    if (!Positive(d.mass) || !Positive(d.volume) || !Positive(d.durability)) { error = d.id + ": mass, volume and durability are not negative"; return false; }
    if (!d.properties.isVoid() && !d.properties.isObject()) { error = d.id + ": properties is an object"; return false; }
    definitions_[d.id] = std::move(d);
    return true;
}

bool ItemWorld::DefineCatalog(const juce::var& catalog, juce::String& error)
{
    const auto list = catalog.isArray() ? catalog : catalog.getProperty("items", {});
    const auto* items = list.getArray();
    if (items == nullptr) { error = "a catalog is an array of items or {\"items\": [...]}"; return false; }
    for (const auto& entry : *items)
        if (!Define(entry, error)) return false;
    return true;
}

const Definition* ItemWorld::FindDefinition(const juce::String& id) const
{
    const auto found = definitions_.find(id);
    return found == definitions_.end() ? nullptr : &found->second;
}

juce::var ItemWorld::DefinitionJson(const Definition& d)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("id", d.id);
    o->setProperty("name", d.name);
    if (d.category.isNotEmpty()) o->setProperty("category", d.category);
    if (d.description.isNotEmpty()) o->setProperty("description", d.description);
    if (d.icon.isNotEmpty()) o->setProperty("icon", d.icon);
    if (!d.tags.isEmpty()) o->setProperty("tags", TagList(d.tags));
    o->setProperty("maxStack", d.maxStack);
    o->setProperty("mass", d.mass);
    o->setProperty("volume", d.volume);
    if (!d.garment.isVoid()) o->setProperty("garment", d.garment);
    if (d.object.isNotEmpty()) o->setProperty("object", d.object);
    if (d.durability > 0) o->setProperty("durability", d.durability);
    if (!d.fits.isEmpty()) o->setProperty("fits", TagList(d.fits));
    if (d.socket.isNotEmpty()) o->setProperty("socket", d.socket);
    if (!d.grip.isVoid()) o->setProperty("grip", d.grip);
    if (!d.stow.isVoid()) o->setProperty("stow", d.stow);
    if (d.container) o->setProperty("container", SpecJson(*d.container));
    if (!d.properties.isVoid()) o->setProperty("properties", d.properties);
    if (!d.behaviors.isVoid()) o->setProperty("behaviors", d.behaviors);
    return o;
}

// ---- Containers -------------------------------------------------------------------------------------------------

bool ItemWorld::AttachContainer(const juce::String& entity, const ContainerSpec& spec, juce::String& error)
{
    if (entity.isEmpty()) { error = "no entity"; return false; }
    const auto container = EntityContainer(entity);
    for (const auto id : Contents(container)) {
        const auto& slot = items_.at(id).at.slot;
        const bool kept = slot.isEmpty() ? spec.storage
            : std::any_of(spec.slots.begin(), spec.slots.end(), [&](const Slot& s) { return s.name == slot; });
        if (!kept) { error = "the new spec has no place for item " + juce::String(id); return false; }
    }
    entityContainers_[container] = spec;
    Touch(container);
    return true;
}

bool ItemWorld::DetachContainer(const juce::String& entity, juce::String& error)
{
    const auto container = EntityContainer(entity);
    if (!entityContainers_.contains(container)) { error = "not a container"; return false; }
    if (!Contents(container).empty()) { error = "the container is not empty"; return false; }
    entityContainers_.erase(container);
    Touch(container);
    return true;
}

const ContainerSpec* ItemWorld::Spec(const juce::String& container) const
{
    if (const auto found = entityContainers_.find(container); found != entityContainers_.end()) return &found->second;
    if (const auto id = ParseItemContainer(container)) {
        const auto* item = Find(id);
        const auto* definition = item ? FindDefinition(item->definition) : nullptr;
        if (definition && definition->container) return &*definition->container;
    }
    return nullptr;
}

bool ItemWorld::IsContainer(const juce::String& container) const
{
    return Spec(container) != nullptr || (container.startsWith("world:") && container.length() > 6);
}

bool ItemWorld::ResolvePlace(const Location& at, Place& place, juce::String& reason) const
{
    static const Rules worldRules{1};
    if (at.container.startsWith("world:") && at.container.length() > 6) {
        if (at.slot.isNotEmpty()) { reason = "a world place has no slots"; return false; }
        place = {&worldRules, "world", {}};
        return true;
    }
    const auto* spec = Spec(at.container);
    if (spec == nullptr) { reason = "'" + at.container + "' is not a container"; return false; }
    if (at.slot.isEmpty()) {
        if (!spec->storage) { reason = "'" + at.container + "' has only slots"; return false; }
        place = {&spec->storageRules, "stored", {}};
        return true;
    }
    for (const auto& slot : spec->slots)
        if (slot.name == at.slot) { place = {&slot.rules, slot.role, slot.kind}; return true; }
    reason = "'" + at.container + "' has no slot '" + at.slot + "'";
    return false;
}

bool ItemWorld::Accepts(const Definition& d, const Place& place, juce::String& reason) const
{
    const auto& rules = *place.rules;
    if (!rules.acceptAny.isEmpty() && std::none_of(rules.acceptAny.begin(), rules.acceptAny.end(), [&](const auto& t) { return d.tags.contains(t); })) {
        reason = d.id + " is not accepted here"; return false;
    }
    for (const auto& tag : rules.requireAll)
        if (!d.tags.contains(tag)) { reason = d.id + " lacks '" + tag + "'"; return false; }
    for (const auto& tag : rules.reject)
        if (d.tags.contains(tag)) { reason = d.id + " is refused here ('" + tag + "')"; return false; }
    if (!rules.acceptContainers && d.container) { reason = "containers are not accepted here"; return false; }
    if ((place.role == "equipped" || place.role == "held") && place.kind.isNotEmpty() && !d.fits.contains(place.kind)) {
        reason = d.id + " does not fit a '" + place.kind + "' slot"; return false;
    }
    return true;
}

// ---- Queries ----------------------------------------------------------------------------------------------------

const Instance* ItemWorld::Find(ItemId id) const
{
    const auto found = items_.find(id);
    return found == items_.end() ? nullptr : &found->second;
}

std::vector<ItemId> ItemWorld::Contents(const juce::String& container) const
{
    const auto found = byContainer_.find(container);
    return found == byContainer_.end() ? std::vector<ItemId>{} : found->second;
}

std::vector<ItemId> ItemWorld::At(const Location& at) const
{
    std::vector<ItemId> result;
    for (const auto id : Contents(at.container))
        if (items_.at(id).at.slot == at.slot) result.push_back(id);
    return result;
}

std::vector<ItemId> ItemWorld::InSlot(const juce::String& container, const juce::String& slot) const { return At({container, slot}); }

State ItemWorld::StateOf(ItemId id) const
{
    const auto* item = Find(id);
    if (item == nullptr) return State::none;
    Place place;
    juce::String reason;
    if (!ResolvePlace(item->at, place, reason)) return State::stored;
    return place.role == "world" ? State::world : place.role == "equipped" ? State::equipped : place.role == "held" ? State::held : State::stored;
}

std::vector<ItemId> ItemWorld::AllItems() const
{
    std::vector<ItemId> ids;
    ids.reserve(items_.size());
    for (const auto& [id, item] : items_) ids.push_back(id);
    return ids;
}

const Slot* ItemWorld::FindSlot(const juce::String& container, const juce::String& slot) const
{
    const auto* spec = Spec(container);
    if (spec == nullptr || slot.isEmpty()) return nullptr;
    for (const auto& s : spec->slots)
        if (s.name == slot) return &s;
    return nullptr;
}

std::optional<Attachment> ItemWorld::AttachmentOf(ItemId id, bool withoutSocket) const
{
    const auto* item = Find(id);
    if (item == nullptr) return std::nullopt;
    const auto* slot = FindSlot(item->at.container, item->at.slot);
    if (slot == nullptr || (slot->role != "equipped" && slot->role != "held")) return std::nullopt;
    const auto* definition = FindDefinition(item->definition);
    Attachment out;
    out.socket = slot->socket.isNotEmpty() ? slot->socket : definition != nullptr ? definition->socket : juce::String{};
    out.held = slot->role == "held";
    if (out.socket.isEmpty() && !withoutSocket) return std::nullopt;
    // Up the chain: each containing item must itself be worn or held.
    auto container = item->at.container;
    for (int depth = 0; container.startsWith("item:") && depth < 64; ++depth) {
        const auto* holder = Find(ParseItemContainer(container));
        if (holder == nullptr) return std::nullopt;
        const auto* holderSlot = FindSlot(holder->at.container, holder->at.slot);
        if (holderSlot == nullptr || (holderSlot->role != "equipped" && holderSlot->role != "held")) return std::nullopt;
        container = holder->at.container;
    }
    if (!container.startsWith("entity:")) return std::nullopt;
    out.entity = container.substring(7);
    return out;
}

juce::var ItemWorld::Property(ItemId id, const juce::String& name) const
{
    const auto* item = Find(id);
    if (item == nullptr) return {};
    if (item->properties.hasProperty(name)) return item->properties.getProperty(name, {});
    const auto* d = FindDefinition(item->definition);
    return d ? d->properties.getProperty(name, {}) : juce::var();
}

double ItemWorld::UnitMass(const Instance& item) const
{
    const auto* d = FindDefinition(item.definition);
    return d ? d->mass : 0.0;
}

double ItemWorld::Mass(ItemId id) const
{
    const auto* item = Find(id);
    if (item == nullptr) return 0.0;
    return UnitMass(*item) * item->quantity + ContentsMass(ItemContainer(id));
}

double ItemWorld::ContentsMass(const juce::String& container) const
{
    double total = 0.0;
    for (const auto id : Contents(container)) total += Mass(id);
    return total;
}

int ItemWorld::Count(const juce::String& container, const juce::String& definition, bool nested) const
{
    int total = 0;
    for (const auto id : Contents(container)) {
        const auto& item = items_.at(id);
        if (item.definition == definition) total += item.quantity;
        if (nested) total += Count(ItemContainer(id), definition, true);
    }
    return total;
}

juce::String ItemWorld::Parent(const juce::String& container) const
{
    const auto id = ParseItemContainer(container);
    const auto* item = id ? Find(id) : nullptr;
    return item ? item->at.container : juce::String();
}

juce::String ItemWorld::Root(const juce::String& container) const
{
    auto current = container;
    for (int guard = 0; guard < 256; ++guard) {
        const auto parent = Parent(current);
        if (parent.isEmpty()) return current;
        current = parent;
    }
    return current;
}

bool ItemWorld::Descends(const juce::String& container, ItemId ancestor) const
{
    auto current = container;
    for (int guard = 0; guard < 256 && current.startsWith("item:"); ++guard) {
        if (ParseItemContainer(current) == ancestor) return true;
        current = Parent(current);
    }
    return false;
}

std::set<juce::String> ItemWorld::Reachable(const std::set<juce::String>& roots) const
{
    std::set<juce::String> result;
    std::vector<juce::String> pending(roots.begin(), roots.end());
    while (!pending.empty()) {
        const auto container = pending.back();
        pending.pop_back();
        if (!result.insert(container).second) continue;
        for (const auto id : Contents(container)) {
            const auto* d = FindDefinition(items_.at(id).definition);
            if (d && d->container) pending.push_back(ItemContainer(id));
        }
    }
    return result;
}

bool ItemWorld::Stackable(const Instance& a, const Instance& b) const
{
    return a.definition == b.definition && a.condition == b.condition
        && juce::JSON::toString(a.properties, true) == juce::JSON::toString(b.properties, true);
}

// ---- Placement --------------------------------------------------------------------------------------------------

bool ItemWorld::CheckPlacement(const Instance& item, int quantity, const Location& to, ItemId& mergeInto, juce::String& reason) const
{
    mergeInto = 0;
    const auto* d = FindDefinition(item.definition);
    if (d == nullptr) { reason = "unknown item '" + item.definition + "'"; return false; }
    if (quantity < 1 || quantity > item.quantity) { reason = "quantity out of range"; return false; }
    Place place;
    if (!ResolvePlace(to, place, reason) || !Accepts(*d, place, reason)) return false;
    if (item.id != 0 && (ParseItemContainer(to.container) == item.id || Descends(to.container, item.id))) {
        reason = "an item cannot go inside itself"; return false;
    }

    std::vector<ItemId> occupants;
    for (const auto id : At(to)) if (id != item.id) occupants.push_back(id);
    const bool whole = quantity == item.quantity;
    const double moved = whole && item.id != 0 ? Mass(item.id) : d->mass * quantity;
    if (place.role != "world" && d->maxStack > 1)
        for (const auto id : occupants) {
            const auto& other = items_.at(id);
            if (Stackable(other, item) && other.quantity + quantity <= d->maxStack) { mergeInto = id; break; }
        }
    const auto& rules = *place.rules;
    if (mergeInto == 0 && rules.maxEntries >= 0 && static_cast<int>(occupants.size()) >= rules.maxEntries) { reason = "no room"; return false; }
    if (rules.maxMass >= 0) {
        double mass = moved;
        for (const auto id : occupants) mass += Mass(id);
        if (mass > rules.maxMass + 1e-9) { reason = "too heavy"; return false; }
    }
    if (rules.maxVolume >= 0) {
        double volume = d->volume * quantity;
        for (const auto id : occupants) {
            const auto* od = FindDefinition(items_.at(id).definition);
            volume += od ? od->volume * items_.at(id).quantity : 0.0;
        }
        if (volume > rules.maxVolume + 1e-9) { reason = "does not fit"; return false; }
    }
    // Carry limits of every container up the chain, unless the item is already inside that container.
    auto current = to.container;
    for (int guard = 0; guard < 256 && current.isNotEmpty(); ++guard, current = Parent(current)) {
        const auto* spec = Spec(current);
        if (spec == nullptr || spec->totalMass < 0) continue;
        bool inside = false;
        if (item.id != 0)
            for (auto c = item.at.container; c.isNotEmpty() && !inside; c = Parent(c)) inside = c == current;
        if (!inside && ContentsMass(current) + moved > spec->totalMass + 1e-9) { reason = "over the carry limit of '" + current + "'"; return false; }
    }
    return true;
}

bool ItemWorld::CanPlace(ItemId id, int quantity, const Location& to, juce::String& reason) const
{
    const auto* item = Find(id);
    if (item == nullptr) { reason = "no such item"; return false; }
    ItemId merge = 0;
    return CheckPlacement(*item, quantity <= 0 ? item->quantity : quantity, to, merge, reason);
}

void ItemWorld::Touch(const juce::String& container)
{
    if (container.isEmpty()) return;
    revisions_[container] = ++revision_;
    dirty_.insert(container);
}

void ItemWorld::Link(ItemId id) { byContainer_[items_.at(id).at.container].push_back(id); }

void ItemWorld::Unlink(ItemId id)
{
    const auto& container = items_.at(id).at.container;
    auto found = byContainer_.find(container);
    if (found == byContainer_.end()) return;
    auto& list = found->second;
    list.erase(std::remove(list.begin(), list.end(), id), list.end());
    if (list.empty()) byContainer_.erase(found);
}

ItemId ItemWorld::Create(const juce::String& definition, int quantity, const Location& at, juce::String& error, const juce::var& properties)
{
    const auto* d = FindDefinition(definition);
    if (d == nullptr) { error = "unknown item '" + definition + "'"; return 0; }
    if (quantity < 1 || quantity > d->maxStack) { error = "quantity must be 1 to " + juce::String(d->maxStack); return 0; }
    if (!properties.isVoid() && !properties.isObject()) { error = "properties is an object"; return 0; }
    Instance item{0, definition, quantity, d->durability, properties, at};
    ItemId merge = 0;
    if (!CheckPlacement(item, quantity, at, merge, error)) return 0;
    if (merge != 0) {
        items_.at(merge).quantity += quantity;
        Touch(at.container);
        return merge;
    }
    item.id = nextId_++;
    items_.emplace(item.id, item);
    Link(item.id);
    Touch(at.container);
    return item.id;
}

ItemId ItemWorld::Move(ItemId id, int quantity, const Location& to, juce::String& error)
{
    auto found = items_.find(id);
    if (found == items_.end()) { error = "no such item"; return 0; }
    const int amount = quantity <= 0 ? found->second.quantity : quantity;
    if (to == found->second.at && amount == found->second.quantity) return id;
    ItemId merge = 0;
    if (!CheckPlacement(found->second, amount, to, merge, error)) return 0;
    const auto from = found->second.at.container;
    if (merge != 0) {
        items_.at(merge).quantity += amount;
        if (amount == found->second.quantity) { Unlink(id); items_.erase(id); }
        else found->second.quantity -= amount;
        Touch(from);
        Touch(to.container);
        return merge;
    }
    if (amount == found->second.quantity) {
        Unlink(id);
        found->second.at = to;
        Link(id);
        Touch(from);
        Touch(to.container);
        return id;
    }
    Instance split = found->second;
    split.id = nextId_++;
    split.quantity = amount;
    split.at = to;
    found->second.quantity -= amount;
    items_.emplace(split.id, split);
    Link(split.id);
    Touch(from);
    Touch(to.container);
    return split.id;
}

void ItemWorld::DestroyRecursive(ItemId id)
{
    const auto inside = ItemContainer(id);
    for (const auto child : Contents(inside)) DestroyRecursive(child);
    if (const auto* d = FindDefinition(items_.at(id).definition); d && d->container) Touch(inside);
    const auto container = items_.at(id).at.container;
    Unlink(id);
    items_.erase(id);
    Touch(container);
}

bool ItemWorld::Destroy(ItemId id)
{
    if (!items_.contains(id)) return false;
    DestroyRecursive(id);
    return true;
}

bool ItemWorld::SetQuantity(ItemId id, int quantity)
{
    auto found = items_.find(id);
    if (found == items_.end() || quantity < 0) return false;
    if (quantity == 0) return Destroy(id);
    const auto* d = FindDefinition(found->second.definition);
    if (d && quantity > d->maxStack) return false;
    found->second.quantity = quantity;
    Touch(found->second.at.container);
    return true;
}

bool ItemWorld::SetCondition(ItemId id, double condition)
{
    auto found = items_.find(id);
    if (found == items_.end() || !std::isfinite(condition)) return false;
    const auto* d = FindDefinition(found->second.definition);
    found->second.condition = std::clamp(condition, 0.0, d ? d->durability : 0.0);
    Touch(found->second.at.container);
    return true;
}

bool ItemWorld::SetProperty(ItemId id, const juce::String& name, const juce::var& value)
{
    auto found = items_.find(id);
    if (found == items_.end() || !ValidName(name)) return false;
    auto& properties = found->second.properties;
    if (!properties.isObject()) properties = new juce::DynamicObject();
    if (value.isVoid()) properties.getDynamicObject()->removeProperty(name);
    else properties.getDynamicObject()->setProperty(name, value);
    Touch(found->second.at.container);
    return true;
}

// ---- Documents --------------------------------------------------------------------------------------------------

juce::var ItemWorld::ContainerDocument(const juce::String& container) const
{
    const auto spec = entityContainers_.find(container);
    const auto contents = Contents(container);
    if (spec == entityContainers_.end() && contents.empty()) return {};
    auto* document = new juce::DynamicObject();
    if (spec != entityContainers_.end()) document->setProperty("spec", SpecJson(spec->second));
    juce::Array<juce::var> list;
    for (const auto id : contents) {
        const auto& item = items_.at(id);
        auto* entry = new juce::DynamicObject();
        entry->setProperty("id", static_cast<juce::int64>(item.id));
        entry->setProperty("def", item.definition);
        entry->setProperty("qty", item.quantity);
        if (item.condition != 0.0) entry->setProperty("cond", item.condition);
        if (item.at.slot.isNotEmpty()) entry->setProperty("slot", item.at.slot);
        if (item.properties.isObject()) entry->setProperty("props", item.properties);
        list.add(entry);
    }
    document->setProperty("items", list);
    return document;
}

bool ItemWorld::LoadContainerDocument(const juce::String& container, const juce::var& document, juce::String& error)
{
    if (!document.isObject()) { error = container + ": not an object"; return false; }
    if (document.hasProperty("spec")) {
        auto spec = ParseSpec(document.getProperty("spec", {}), error);
        if (!spec) { error = container + ": " + error; return false; }
        entityContainers_[container] = std::move(*spec);
    }
    if (const auto* list = document.getProperty("items", {}).getArray()) {
        for (const auto& entry : *list) {
            Instance item;
            item.id = static_cast<juce::int64>(entry.getProperty("id", 0));
            item.definition = Text(entry, "def");
            item.quantity = static_cast<int>(entry.getProperty("qty", 1));
            item.condition = Number(entry, "cond", 0.0);
            item.properties = entry.getProperty("props", {});
            item.at = {container, Text(entry, "slot")};
            if (item.id <= 0 || items_.contains(item.id) || item.definition.isEmpty() || item.quantity < 1) {
                error = container + ": bad or duplicate item " + juce::String(item.id); return false;
            }
            nextId_ = std::max(nextId_, item.id + 1);
            items_.emplace(item.id, item);
            Link(item.id);
        }
    }
    return true;
}

void ItemWorld::RemoveContainer(const juce::String& container)
{
    for (const auto id : Contents(container)) { Unlink(id); items_.erase(id); }
    entityContainers_.erase(container);
    Touch(container);
}

bool ItemWorld::ApplyContainerDocument(const juce::String& container, const juce::var& document, juce::String& error)
{
    RemoveContainer(container);
    if (document.isVoid()) return true;
    if (const auto* list = document.getProperty("items", {}).getArray())
        for (const auto& entry : *list) {
            const ItemId id = static_cast<juce::int64>(entry.getProperty("id", 0));
            if (const auto* held = Find(id)) { Touch(held->at.container); Unlink(id); items_.erase(id); }
        }
    const bool ok = LoadContainerDocument(container, document, error);
    Touch(container);
    return ok;
}

std::uint64_t ItemWorld::Revision(const juce::String& container) const
{
    const auto found = revisions_.find(container);
    return found == revisions_.end() ? 0 : found->second;
}

std::set<juce::String> ItemWorld::TakeDirty() { return std::exchange(dirty_, {}); }

void ItemWorld::Clear()
{
    ++revision_;
    entityContainers_.clear();
    items_.clear();
    byContainer_.clear();
    revisions_.clear();
    dirty_.clear();
    nextId_ = 1;
}
} // namespace ce::items
