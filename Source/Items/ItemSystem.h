#pragma once

// Generic items and inventories (docs/ITEMS_AND_INVENTORY.md).
//
// The Engine owns the model: what an item is, where each one is, and whether a move is allowed by the rules a game gave
// it. A game owns the content and the meaning: its catalog of definitions, which entities are containers, what their
// slots are called and accept, and what an item does when used. Nothing here knows about any one game.
//
// Every item instance is in exactly one place, a Location: a container and, optionally, one of its named slots.
//   entity:<instanceId>   a container a game attached to an entity (a character, chest, horse, wagon, building).
//   item:<itemId>         the inside of an item whose definition is a container (a backpack, pouch, saddlebag).
//   world:<instanceId>    placed in the world as that entity (spawned from the definition's object).
// An item in a slot whose role is "equipped" or "held" is equipped or held; anywhere else in a container it is stored.

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace ce::items
{
using ItemId = std::int64_t; // 0 is no item

// What a container, or one slot of it, accepts. Every limit is optional (negative = none).
struct Rules {
    int maxEntries = -1;          // distinct stacks
    double maxMass = -1.0;        // kilograms of what is directly inside, contents of containers included
    double maxVolume = -1.0;      // litres of what is directly inside (an item's own volume, not its contents)
    juce::StringArray acceptAny;  // the item must carry at least one of these tags (empty: any)
    juce::StringArray requireAll; // ... and all of these
    juce::StringArray reject;     // ... and none of these
    bool acceptContainers = true; // items that are themselves containers
};

// A named place in a container. "stored" slots are pockets; "equipped" slots are worn (clothing, armor, belt, holster,
// back); "held" slots are hands. `kind` is what an item's `fits` list names (several slots may share a kind, such as
// "hand"). `socket` is the visual attachment point on the entity's rig, separate from the logical slot.
struct Slot {
    juce::String name, kind, role = "stored", socket;
    Rules rules;
    int quick = 0; // 1..9: the desktop number key that draws from or returns to this slot (0 = none)
};

// A place on a character's body where equipment is shown and reached for (docs/EQUIPMENT.md). It is anchored at a
// skeleton joint and offset in one of two frames: `body` (the character's own facing, upright: belts, hips, back,
// shoulders, chest; looking or leaning does not swing them) or `hand` (the hand itself: -Z along the fingers, +Y out of
// the back of the hand, the same convention as a VR controller's grip). `estimate` is where the socket is in the
// character's root space at body height 1, used by the server, which has no posed body; viewers place equipment from
// the posed joints. `reach` is the radius a hand must come within, around `reachOffset` from the socket, to draw or
// return an item (0: not reachable by hand, such as a helmet).
struct Socket {
    enum class Frame { body, hand };
    juce::String name, joint;
    Frame frame = Frame::body;
    std::array<float, 3> offset{}, rotation{}; // metres; degrees (X, Y, Z)
    std::array<float, 3> estimate{};
    std::array<float, 3> reachOffset{};
    float reach = 0.15f;
    int hand = -1; // -1 either hand, 0 left, 1 right
};

// How an item sits in a socket: an offset in the socket's frame. A definition's `grip` is used when the item is held,
// its `stow` when it is worn: {"position":[x,y,z], "rotation":[x,y,z]} in metres and degrees.
struct Offset {
    std::array<float, 3> position{}, rotation{};
};
[[nodiscard]] Offset ParseOffset(const juce::var& json);

struct ContainerSpec {
    bool storage = true;    // has general storage besides its slots
    Rules storageRules;     // applies to general storage
    std::vector<Slot> slots;
    double totalMass = -1.0; // carry limit for everything inside, however deeply nested (negative = none)
};

struct Definition {
    juce::String id, name, category, description, icon;
    juce::StringArray tags;
    int maxStack = 1;
    double mass = 0.0, volume = 0.0;
    juce::String object;          // object definition spawned when placed in the world: visuals, physics, collision
    double durability = 0.0;      // maximum condition; 0 = the item has no condition
    juce::StringArray fits;       // slot kinds it can be equipped or held in
    juce::String socket;          // preferred attachment socket when equipped (a slot's socket wins when it names one)
    juce::var grip;               // held: offset in the hand socket, {"position":[...],"rotation":[...]} (see Offset)
    juce::var stow;               // worn: offset in the slot's socket, same shape
    std::optional<ContainerSpec> container;
    juce::var properties;         // functional attributes (damage, warmth, nutrition ...), game-defined
    juce::var behaviors;          // event -> game request name, game-defined
    juce::var garment;            // {"layers":[...]}: drawn on the body when worn (docs/EQUIPMENT.md, Character/Garments.h)
};

struct Location {
    juce::String container, slot; // empty slot: general storage
    bool operator==(const Location&) const = default;
};

enum class State { none, stored, equipped, held, world };

// Where an equipped or held item is shown: on the entity that owns the container chain, at a socket. An item is shown
// only when every item containing it is itself worn (a knife in a sheath slot on a belt that is worn).
struct Attachment {
    juce::String entity; // instance id of the entity at the top of the chain
    juce::String socket;
    bool held = false;
};

struct Instance {
    ItemId id = 0;
    juce::String definition;
    int quantity = 1;
    double condition = 0.0;
    juce::var properties; // instance overrides of the definition's properties
    Location at;
};

class ItemWorld
{
public:
    // Definitions. A catalog is {"items":[...]} or an array of definition objects; Define replaces one by id.
    bool Define(const juce::var& definition, juce::String& error);
    bool DefineCatalog(const juce::var& catalog, juce::String& error);
    [[nodiscard]] const Definition* FindDefinition(const juce::String& id) const;
    [[nodiscard]] const std::map<juce::String, Definition>& Definitions() const noexcept { return definitions_; }
    static std::optional<ContainerSpec> ParseSpec(const juce::var& json, juce::String& error);
    static juce::var SpecJson(const ContainerSpec& spec);
    static juce::var DefinitionJson(const Definition& definition);

    // Body sockets. The Engine has a standard humanoid set (DefaultSockets); a game adds sockets or replaces them by name.
    bool DefineSocket(const juce::var& json, juce::String& error);
    [[nodiscard]] const Socket* FindSocket(const juce::String& name) const;
    [[nodiscard]] static const std::map<juce::String, Socket>& DefaultSockets();
    [[nodiscard]] juce::var GameSocketsJson() const;
    [[nodiscard]] const std::map<juce::String, Socket>& GameSockets() const noexcept { return sockets_; } // the game's own sockets, as a list (what a replica needs)
    static juce::var SocketJson(const Socket& socket);
    [[nodiscard]] std::uint64_t SocketsRevision() const noexcept { return socketsRevision_; }

    // Containers on entities. Removing one fails while anything is inside.
    bool AttachContainer(const juce::String& entityInstanceId, const ContainerSpec& spec, juce::String& error);
    bool DetachContainer(const juce::String& entityInstanceId, juce::String& error);
    [[nodiscard]] bool IsContainer(const juce::String& container) const;
    [[nodiscard]] const ContainerSpec* Spec(const juce::String& container) const;

    static juce::String EntityContainer(const juce::String& instanceId) { return "entity:" + instanceId; }
    static juce::String ItemContainer(ItemId id) { return "item:" + juce::String(id); }
    static juce::String WorldPlace(const juce::String& instanceId) { return "world:" + instanceId; }

    // Items. A quantity <= 0 in Move means the whole stack. Move returns the id of the stack now at the destination:
    // the same item, a new stack split from it, or the stack it merged into. 0 and an `error` on refusal.
    ItemId Create(const juce::String& definition, int quantity, const Location& at, juce::String& error, const juce::var& properties = {});
    ItemId Move(ItemId id, int quantity, const Location& to, juce::String& error);
    [[nodiscard]] bool CanPlace(ItemId id, int quantity, const Location& to, juce::String& reason) const;
    bool Destroy(ItemId id); // and everything inside it
    bool SetQuantity(ItemId id, int quantity); // 0 destroys
    bool SetCondition(ItemId id, double condition);
    bool SetProperty(ItemId id, const juce::String& name, const juce::var& value);

    [[nodiscard]] const Instance* Find(ItemId id) const;
    [[nodiscard]] State StateOf(ItemId id) const;
    // Where a worn or held item is shown: its character and socket. withoutSocket also answers for an item worn in a slot
    // with no socket (clothing drawn as a garment, docs/EQUIPMENT.md "Worn garments"), with an empty socket.
    [[nodiscard]] std::optional<Attachment> AttachmentOf(ItemId id, bool withoutSocket = false) const;
    [[nodiscard]] const Slot* FindSlot(const juce::String& container, const juce::String& slot) const;
    [[nodiscard]] std::vector<ItemId> Contents(const juce::String& container) const; // in placement order
    [[nodiscard]] std::vector<ItemId> InSlot(const juce::String& container, const juce::String& slot) const;
    [[nodiscard]] juce::var Property(ItemId id, const juce::String& name) const; // instance, else definition
    [[nodiscard]] double Mass(ItemId id) const;                   // the stack, with its contents
    [[nodiscard]] double ContentsMass(const juce::String& container) const;
    [[nodiscard]] int Count(const juce::String& container, const juce::String& definition, bool nested) const;
    // The container that owns this one: the entity or world place at the top of a chain of item containers.
    [[nodiscard]] juce::String Root(const juce::String& container) const;
    // The containers reachable from `roots`: the roots themselves and every item container inside them.
    [[nodiscard]] std::set<juce::String> Reachable(const std::set<juce::String>& roots) const;
    [[nodiscard]] std::size_t ItemCount() const noexcept { return items_.size(); }
    [[nodiscard]] std::vector<ItemId> AllItems() const;

    // Persistence and replication, one document per container: its spec (entity containers) and the items placed
    // directly in it. Void when there is nothing to keep (no items, and not an entity container).
    [[nodiscard]] juce::var ContainerDocument(const juce::String& container) const;
    bool LoadContainerDocument(const juce::String& container, const juce::var& document, juce::String& error);
    // A replica (a client's view): the document replaces what this world held for the container; void removes it. Items in the
    // document that this world held elsewhere move here (the newest document wins).
    bool ApplyContainerDocument(const juce::String& container, const juce::var& document, juce::String& error);
    void RemoveContainer(const juce::String& container);
    [[nodiscard]] std::uint64_t Revision(const juce::String& container) const;
    // Containers changed since the last call. A container whose document is now void (nothing to keep) should be erased.
    std::set<juce::String> TakeDirty();
    // Changes with every change to any container (equipment visuals follow it).
    [[nodiscard]] std::uint64_t GlobalRevision() const noexcept { return revision_; }
    void Clear();

private:
    struct Place { const Rules* rules = nullptr; juce::String role; juce::String kind; };
    bool ResolvePlace(const Location& at, Place& place, juce::String& reason) const;
    bool Accepts(const Definition& definition, const Place& place, juce::String& reason) const;
    [[nodiscard]] std::vector<ItemId> At(const Location& at) const;
    [[nodiscard]] bool Descends(const juce::String& container, ItemId ancestor) const;
    [[nodiscard]] juce::String Parent(const juce::String& container) const; // the container holding an item container
    [[nodiscard]] double UnitMass(const Instance& item) const;
    [[nodiscard]] bool Stackable(const Instance& a, const Instance& b) const;
    bool CheckPlacement(const Instance& item, int quantity, const Location& to, ItemId& mergeInto, juce::String& reason) const;
    void Touch(const juce::String& container);
    void Unlink(ItemId id);
    void Link(ItemId id);
    void DestroyRecursive(ItemId id);

    std::map<juce::String, Definition> definitions_;
    std::map<juce::String, ContainerSpec> entityContainers_; // keyed by full container id ("entity:...")
    std::map<ItemId, Instance> items_;
    std::map<juce::String, std::vector<ItemId>> byContainer_;
    std::map<juce::String, std::uint64_t> revisions_;
    std::set<juce::String> dirty_;
    std::map<juce::String, Socket> sockets_; // the game's sockets
    std::uint64_t socketsRevision_ = 0;
    std::uint64_t revision_ = 0;
    ItemId nextId_ = 1;
};
} // namespace ce::items
