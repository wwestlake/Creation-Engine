// Generic items and inventories (Source/Items): definitions, containers and slots, equip/hold/store/world states,
// stacking, nesting, carry limits, transfer, and persistence round trip through container documents.
#include "Items/ItemSystem.h"

#include <cmath>
#include <iostream>

using namespace ce::items;

namespace
{
int passed = 0, failed = 0;
void Require(bool condition, const char* what)
{
    if (condition) { ++passed; return; }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

const char* kCatalog = R"({"items":[
  {"id":"shirt","name":"Linen shirt","tags":["clothing"],"mass":0.3,"volume":1,"fits":["torso"],"durability":100},
  {"id":"knife","name":"Belt knife","tags":["tool","blade"],"mass":0.2,"volume":0.2,"fits":["holster","hand"],"socket":"hip_r",
   "durability":50,"properties":{"damage":4}},
  {"id":"water","name":"Water skin","tags":["drink"],"mass":1.0,"volume":1,"maxStack":10},
  {"id":"anvil","name":"Anvil","tags":["heavy"],"mass":60,"volume":10},
  {"id":"backpack","name":"Backpack","tags":["bag"],"mass":1.5,"volume":4,"fits":["back"],
   "container":{"rules":{"maxVolume":30,"reject":["bag"]}}},
  {"id":"pouch","name":"Pouch","tags":["pouch"],"mass":0.1,"volume":0.5,"fits":["belt"],"container":{"rules":{"maxEntries":2}}}
]})";

const char* kBody = R"({"rules":{"maxEntries":4},"totalMass":40,"slots":[
  {"name":"torso","kind":"torso","role":"equipped","socket":"spine_03"},
  {"name":"back","kind":"back","role":"equipped","socket":"spine_02"},
  {"name":"belt","kind":"belt","role":"equipped"},
  {"name":"holster_r","kind":"holster","role":"equipped","socket":"thigh_r"},
  {"name":"hand_r","kind":"hand","role":"held","socket":"hand_r"}
]})";
} // namespace

int main()
{
    ItemWorld world;
    juce::String error;
    Require(world.DefineCatalog(juce::JSON::parse(kCatalog), error), "catalog loads");
    Require(!world.Define(juce::JSON::parse(R"({"id":"bad bag","container":{}})"), error), "an invalid id is refused");
    Require(!world.Define(juce::JSON::parse(R"({"id":"bags","maxStack":5,"container":{}})"), error), "a container cannot stack");

    const auto body = ItemWorld::EntityContainer("hero");
    const auto chestEntity = juce::String("chest-1");
    const auto chest = ItemWorld::EntityContainer(chestEntity);
    Require(world.AttachContainer("hero", *ItemWorld::ParseSpec(juce::JSON::parse(kBody), error), error), "character becomes a container");
    Require(world.AttachContainer(chestEntity, *ItemWorld::ParseSpec(juce::JSON::parse(R"({"rules":{"maxVolume":200}})"), error), error), "chest becomes a container");

    // Equipment compatibility and states.
    const auto shirt = world.Create("shirt", 1, {body, "torso"}, error);
    Require(shirt != 0 && world.StateOf(shirt) == State::equipped, "shirt is worn");
    Require(world.Find(shirt)->condition == 100, "new items start at full condition");
    Require(world.Create("knife", 1, {body, "torso"}, error) == 0, "a knife does not fit the torso slot");
    const auto knife = world.Create("knife", 1, {body, "holster_r"}, error);
    Require(knife != 0 && world.StateOf(knife) == State::equipped, "knife holstered");
    Require(world.Move(knife, 0, {body, "hand_r"}, error) == knife && world.StateOf(knife) == State::held, "knife drawn into the hand");
    Require(world.Create("shirt", 1, {body, "torso"}, error) == 0, "one item per equipment slot");

    // A container item, stacking and nesting.
    const auto pack = world.Create("backpack", 1, {body, "back"}, error);
    const auto inPack = ItemWorld::ItemContainer(pack);
    Require(pack != 0 && world.IsContainer(inPack), "backpack worn and is a container");
    const auto water = world.Create("water", 6, {inPack, ""}, error);
    Require(water != 0, "water in the backpack");
    Require(world.Create("water", 3, {inPack, ""}, error) == water && world.Find(water)->quantity == 9, "same items stack");
    const auto water2 = world.Create("water", 2, {inPack, ""}, error);
    Require(water2 != 0 && water2 != water, "a full stack starts a new one");
    Require(world.Count(body, "water", true) == 11 && world.Count(body, "water", false) == 0, "nested count");
    Require(std::abs(world.Mass(pack) - 12.5) < 1e-9, "backpack mass includes its contents");
    Require(world.Create("backpack", 1, {inPack, ""}, error) == 0, "the backpack refuses bags");
    Require(world.Move(pack, 0, {inPack, ""}, error) == 0, "an item cannot go inside itself");
    const auto pouch = world.Create("pouch", 1, {inPack, ""}, error);
    Require(pouch != 0 && world.Move(pack, 0, {ItemWorld::ItemContainer(pouch), ""}, error) == 0, "nor inside something it holds");
    Require(world.Move(pouch, 0, {body, "belt"}, error) == pouch && world.Root(ItemWorld::ItemContainer(pouch)) == body, "pouch moved to the belt");

    // Carry limits through nesting: the anvil fits the chest but would overload the character from inside the pack.
    const auto anvil = world.Create("anvil", 1, {chest, ""}, error);
    Require(anvil != 0, "anvil in the chest");
    Require(world.Move(anvil, 0, {inPack, ""}, error) == 0 && error.contains("carry limit"), "carry limit counts nested contents");
    Require(world.Move(anvil, 0, {body, ""}, error) == 0, "and direct storage");

    // Transfer between containers, splitting a stack.
    const auto moved = world.Move(water, 4, {chest, ""}, error);
    Require(moved != 0 && moved != water && world.Find(water)->quantity == 5 && world.Count(chest, "water", false) == 4, "split a stack into the chest");
    Require(world.Move(moved, 0, {inPack, ""}, error) == water && world.Find(moved) == nullptr && world.Find(water)->quantity == 9, "moving back merges");

    // Condition and properties.
    Require(world.SetCondition(knife, 30) && world.Find(knife)->condition == 30, "condition set");
    Require(world.SetCondition(knife, 500) && world.Find(knife)->condition == 50, "condition clamped to durability");
    Require(static_cast<int>(world.Property(knife, "damage")) == 4, "definition property");
    Require(world.SetProperty(knife, "damage", 6) && static_cast<int>(world.Property(knife, "damage")) == 6, "instance override");

    // World placement keeps contents.
    const auto place = ItemWorld::WorldPlace("dropped-7");
    Require(world.Move(pack, 0, {place, ""}, error) == pack && world.StateOf(pack) == State::world, "backpack dropped in the world");
    Require(world.Count(place, "water", true) == 11, "its contents went with it");
    Require(world.Move(anvil, 0, {place, ""}, error) == 0, "a world place holds one item");
    Require(world.Move(pack, 0, {body, "back"}, error) == pack && world.StateOf(pack) == State::equipped, "picked up and worn again");
    Require(!world.DetachContainer(chestEntity, error), "a container with items cannot be removed");

    // Persistence: every container as a document, reloaded into a fresh world.
    std::map<juce::String, juce::String> rows;
    for (const auto& container : world.TakeDirty()) {
        const auto document = world.ContainerDocument(container);
        if (document.isVoid()) rows.erase(container);
        else rows[container] = juce::JSON::toString(document, true);
    }
    Require(!rows.contains(place), "an emptied world place leaves no row");
    ItemWorld restored;
    Require(restored.DefineCatalog(juce::JSON::parse(kCatalog), error), "catalog reloads");
    bool loaded = true;
    for (const auto& [container, text] : rows) loaded = restored.LoadContainerDocument(container, juce::JSON::parse(text), error) && loaded;
    Require(loaded, "documents reload");
    Require(restored.ItemCount() == world.ItemCount(), "same item count");
    Require(restored.Count(body, "water", true) == 11 && restored.StateOf(knife) == State::held, "contents and states survive");
    Require(std::abs(restored.Mass(pack) - world.Mass(pack)) < 1e-9 && restored.Find(knife)->condition == 50, "mass and condition survive");
    Require(static_cast<int>(restored.Property(knife, "damage")) == 6, "instance properties survive");
    Require(restored.Move(water2, 0, {chest, ""}, error) == water2, "restored items still transfer");
    Require(restored.Create("knife", 1, {chest, ""}, error) > anvil, "new ids continue past restored ones");

    // A replica (a client's view) follows container documents, whatever order they arrive in.
    ItemWorld replica;
    Require(replica.DefineCatalog(juce::JSON::parse(kCatalog), error), "replica catalog");
    restored.TakeDirty();
    for (const auto& container : restored.Reachable({body, chest}))
        replica.ApplyContainerDocument(container, restored.ContainerDocument(container), error);
    Require(replica.Count(body, "water", true) == restored.Count(body, "water", true) && replica.ItemCount() == restored.ItemCount(), "replica matches");
    Require(restored.Move(water, 0, {chest, ""}, error) != 0, "server moves water to the chest");
    const auto changed = restored.TakeDirty();
    for (auto it = changed.rbegin(); it != changed.rend(); ++it)
        Require(replica.ApplyContainerDocument(*it, restored.ContainerDocument(*it), error), "replica applies a change");
    Require(replica.Count(chest, "water", false) == restored.Count(chest, "water", false) && replica.ItemCount() == restored.ItemCount(), "replica follows the move");

    // Destroying a container destroys its contents and erases its row.
    restored.TakeDirty();
    Require(restored.Destroy(pack) && restored.Count(body, "water", true) == 0, "destroying the pack destroys its contents");
    const auto dirty = restored.TakeDirty();
    Require(dirty.contains(inPack) && restored.ContainerDocument(inPack).isVoid(), "the pack's row is erased");

    std::cout << "ItemSystemSmoke " << passed << "/" << (passed + failed) << "\n";
    return failed == 0 ? 0 : 1;
}
