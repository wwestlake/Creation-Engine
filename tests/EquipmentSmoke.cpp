// Equipment on the body (Source/Items/Equipment.h, docs/EQUIPMENT.md): sockets, where worn and held items attach
// (through nested harness slots), socket and item poses, VR hands drawing, returning and dropping with hysteresis and
// tracking loss, and desktop quick slots and holstering.
#include "Items/Equipment.h"
#include "Character/Garments.h"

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
bool Near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) <= tolerance; }
bool Near(V3 a, V3 b, float tolerance = 1e-3f) { return Near(a[0], b[0], tolerance) && Near(a[1], b[1], tolerance) && Near(a[2], b[2], tolerance); }

const char* kCatalog = R"({"items":[
  {"id":"knife","tags":["blade"],"mass":0.2,"fits":["sheath","hand"],"object":"Knife",
   "grip":{"position":[0,0,-0.05],"rotation":[0,0,0]},"stow":{"position":[0,-0.1,0],"rotation":[0,0,90]}},
  {"id":"hatchet","tags":["tool"],"mass":0.9,"fits":["hip","hand"],"object":"Hatchet"},
  {"id":"rock","tags":["stone"],"mass":1,"fits":["hand"],"object":"Rock"},
  {"id":"belt","tags":["belt"],"mass":0.3,"fits":["belt"],"object":"Belt",
   "container":{"storage":false,"slots":[{"name":"sheath","kind":"sheath","role":"equipped","socket":"hip_l","quick":2}]}}
]})";

const char* kBody = R"({"storage":false,"slots":[
  {"name":"belt","kind":"belt","role":"equipped","socket":"belt_front"},
  {"name":"hip_r","kind":"hip","role":"equipped","socket":"hip_r","quick":1},
  {"name":"left","kind":"hand","role":"held","socket":"hand_l"},
  {"name":"right","kind":"hand","role":"held","socket":"hand_r"}
]})";
} // namespace

int main()
{
    std::cout << std::unitbuf;
    // ---- Rotations and poses ------------------------------------------------------------------------------------
    {
        const V3 euler{ 0.3f, -0.7f, 1.1f };
        Require(Near(ToEuler(FromEuler(euler)), euler), "euler round trip");
        const auto q = FromEuler({ 0.0f, 0.0f, 1.5707963f });
        Require(Near(Rotate(q, { 1, 0, 0 }), { 0, 1, 0 }), "Z rotation turns X to Y");
        const auto axes = FromAxes({ 0, 1, 0 }, { -1, 0, 0 }, { 0, 0, 1 });
        Require(Near(Rotate(axes, { 1, 0, 0 }), { 0, 1, 0 }), "FromAxes maps X to its first column");
        const auto composed = Compose({ { 1, 0, 0 }, q }, { { 1, 0, 0 }, {} });
        Require(Near(composed.position, { 1, 1, 0 }), "compose rotates then translates the child");
    }

    // ---- Sockets ------------------------------------------------------------------------------------------------
    ItemWorld world;
    juce::String error;
    Require(world.DefineCatalog(juce::JSON::parse(kCatalog), error), "catalog");
    for (const char* name : { "hand_l", "hand_r", "hip_l", "hip_r", "belt_front", "belt_back", "back", "chest", "shoulder_l",
                              "shoulder_r", "thigh_l", "thigh_r", "wrist_l", "wrist_r", "head" })
        Require(world.FindSocket(name) != nullptr, "standard socket present");
    Require(world.FindSocket("hand_r")->frame == Socket::Frame::hand && world.FindSocket("hip_r")->joint == "pelvis", "socket frames and joints");
    Require(world.GameSocketsJson().getArray()->isEmpty(), "no game sockets yet");
    const auto before = world.SocketsRevision();
    Require(world.DefineSocket(juce::JSON::parse(R"({"name":"hip_r","offset":[0.22,-0.05,0.02],"reach":0.18})"), error), "game adjusts a socket");
    Require(world.FindSocket("hip_r")->joint == "pelvis" && Near(world.FindSocket("hip_r")->reach, 0.18f), "adjusting keeps the rest of the socket");
    Require(world.DefineSocket(juce::JSON::parse(R"([{"name":"saddle_l","joint":"spine_01","estimate":[-0.3,1.1,0]}])"), error), "game adds a socket");
    Require(world.SocketsRevision() != before && world.GameSocketsJson().getArray()->size() == 2, "game sockets replicate");
    Require(!world.DefineSocket(juce::JSON::parse(R"({"name":"nojoint"})"), error), "a new socket needs a joint");
    Require(!world.DefineSocket(juce::JSON::parse(R"({"name":"hip_r","frame":"elbow"})"), error), "frame is body or hand");
    {
        ItemWorld replica;
        const auto list = world.GameSocketsJson();
        for (const auto& s : *list.getArray()) replica.DefineSocket(s, error);
        Require(Near(replica.FindSocket("hip_r")->offset, world.FindSocket("hip_r")->offset) && replica.FindSocket("saddle_l") != nullptr,
                "a replica gets the game's sockets");
    }

    const auto* hip = world.FindSocket("hip_l");
    const auto socketPose = SocketPose(*hip, { { 0, 1, 0 }, {} });
    Require(Near(socketPose.position, { -0.19f, 0.94f, 0.0f }), "body socket offsets from its joint");
    const auto* back = world.FindSocket("back");
    Require(Near(ReachPoint(*back, SocketPose(*back, { {}, {} })), { 0.0f, 0.17f, 0.15f }), "the back is reached over the shoulder");
    Require(Near(EstimatedLocalPose(*hip, 1.1f).position, { -0.209f, 1.012f, 0.0f }), "server estimate scales with height");

    // ---- Where worn and held items attach ----------------------------------------------------------------------
    const auto spec = ItemWorld::ParseSpec(juce::JSON::parse(kBody), error);
    Require(spec && spec->slots[1].quick == 1, "quick key parsed");
    Require(world.AttachContainer("hero", *spec, error), "character container");
    const auto body = ItemWorld::EntityContainer("hero");
    Require(HandSlot(world, body, 0) == "left" && HandSlot(world, body, 1) == "right", "hand slots by socket");
    const auto belt = world.Create("belt", 1, { body, "" }, error);
    Require(belt == 0, "no general storage on the body");
    const auto beltId = world.Create("belt", 1, { body, "belt" }, error);
    const auto knife = world.Create("knife", 1, { ItemWorld::ItemContainer(beltId), "sheath" }, error);
    const auto hatchet = world.Create("hatchet", 1, { body, "hip_r" }, error);
    Require(beltId != 0 && knife != 0 && hatchet != 0, "worn belt, sheathed knife, hatchet at the hip");
    const auto onKnife = world.AttachmentOf(knife);
    Require(onKnife && onKnife->entity == "hero" && onKnife->socket == "hip_l" && !onKnife->held, "a sheathed knife shows at the left hip");
    Require(world.AttachmentOf(beltId) && world.AttachmentOf(beltId)->socket == "belt_front", "the belt shows at the front");
    Require(world.Move(knife, 0, { body, "right" }, error) == knife, "draw the knife");
    Require(world.AttachmentOf(knife) && world.AttachmentOf(knife)->held && world.AttachmentOf(knife)->socket == "hand_r", "a held knife is in the hand");
    Require(HeldItem(world, body, 1) == knife, "HeldItem");
    Require(Near(Local(ItemOffset(*world.FindDefinition("knife"), true)).position, { 0, 0, -0.05f }), "grip offset");
    Require(Near(ItemOffset(*world.FindDefinition("knife"), false).rotation[2], 90.0f), "stow offset");
    const auto rev = world.GlobalRevision();
    Require(world.Move(knife, 0, { ItemWorld::ItemContainer(beltId), "sheath" }, error) != 0 && world.GlobalRevision() != rev, "sheathe it again");

    // ---- Reachable slots ---------------------------------------------------------------------------------------
    const auto place = [&](const Socket& socket) -> std::optional<Pose> { return SocketPose(socket, { {}, {} }); };
    const auto slots = ReachableSlots(world, body, place);
    const auto find = [&](const juce::String& container, const juce::String& slot) -> const ReachableSlot* {
        for (const auto& s : slots) if (s.at.container == container && s.at.slot == slot) return &s;
        return nullptr;
    };
    const auto* sheath = find(ItemWorld::ItemContainer(beltId), "sheath");
    const auto* hipR = find(body, "hip_r");
    Require(sheath && sheath->occupant == knife && hipR && hipR->occupant == hatchet, "worn harness slots are reachable");
    Require(find(body, "right") == nullptr, "hands are not reach targets");

    // ---- VR hands ----------------------------------------------------------------------------------------------
    HandEquipment hands;
    const std::array<Location, 2> handSlots{ Location{ body, "left" }, Location{ body, "right" } };
    const auto accepts = [&](ItemId id, const Location& at) { juce::String r; return world.CanPlace(id, 0, at, r); };
    const auto at = [](V3 p, float grip, bool tracked = true) { return HandEquipment::HandInput{ tracked, p, grip }; };
    std::array<ItemId, 2> held{};
    const V3 far{ 0, 0, -1 };
    auto requests = hands.Update({ at(far, 0), at(hipR->point, 0) }, slots, held, handSlots, accepts);
    Require(requests.empty() && hands.Claims(1) && !hands.Claims(0) && hands.TakePulse(1) && !hands.TakePulse(1), "a hand at the hip claims it, pulses once");
    requests = hands.Update({ at(far, 0), at(hipR->point, 0.5f) }, slots, held, handSlots, accepts);
    Require(requests.empty(), "half a grip does nothing");
    requests = hands.Update({ at(far, 0), at(hipR->point, 0.8f, false) }, slots, held, handSlots, accepts);
    Require(requests.empty() && !hands.Claims(1), "no draw while the hand is not tracked");
    requests = hands.Update({ at(far, 0), at(hipR->point, 0.2f) }, slots, held, handSlots, accepts);
    requests = hands.Update({ at(far, 0), at(hipR->point, 0.8f) }, slots, held, handSlots, accepts);
    Require(requests.size() == 1 && requests[0].kind == ItemRequest::Kind::move && requests[0].item == hatchet
            && requests[0].to == handSlots[1] && requests[0].hand == 1, "grip at the hip draws the hatchet into the right hand");
    Require(world.Move(hatchet, 0, handSlots[1], error) != 0, "server applies the draw");
    held[1] = hatchet;
    const auto slots2 = ReachableSlots(world, body, place);
    const auto hipPoint = hipR->point;
    requests = hands.Update({ at(far, 0), at({ 0, 0.5f, -0.5f }, 0.6f) }, slots2, held, handSlots, accepts);
    Require(requests.empty() && hands.Claims(1), "holding keeps the hand claimed; easing the grip above release keeps holding");
    requests = hands.Update({ at(far, 0), at({ hipPoint[0] + 0.2f, hipPoint[1], hipPoint[2] }, 0.6f) }, slots2, held, handSlots, accepts);
    Require(!(hands.Candidate(1) == Location{ body, "hip_r" }), "just outside the radius is not a candidate");
    requests = hands.Update({ at(far, 0), at(hipPoint, 0.6f) }, slots2, held, handSlots, accepts);
    Require(hands.Candidate(1) == (Location{ body, "hip_r" }), "the empty hip takes the hatchet back");
    requests = hands.Update({ at(far, 0), at({ hipPoint[0] + 0.2f, hipPoint[1], hipPoint[2] }, 0.6f) }, slots2, held, handSlots, accepts);
    Require(hands.Candidate(1) == (Location{ body, "hip_r" }), "the margin keeps the candidate just outside the radius");
    requests = hands.Update({ at(far, 0), at(hipPoint, 0.1f) }, slots2, held, handSlots, accepts);
    Require(requests.size() == 1 && requests[0].item == hatchet && requests[0].to == (Location{ body, "hip_r" }), "release at the hip returns it");
    Require(world.Move(hatchet, 0, { body, "hip_r" }, error) != 0, "server applies the return");
    held[1] = 0;
    // Draw the knife with the left hand from the sheath and let go away from the body: it drops.
    const auto sheathPoint = sheath->point;
    hands.Update({ at(sheathPoint, 0.1f), at(far, 0) }, slots2, held, handSlots, accepts);
    requests = hands.Update({ at(sheathPoint, 0.9f), at(far, 0) }, slots2, held, handSlots, accepts);
    Require(requests.size() == 1 && requests[0].item == knife && requests[0].to == handSlots[0], "left hand draws from the sheath");
    world.Move(knife, 0, handSlots[0], error);
    held[0] = knife;
    const auto slots3 = ReachableSlots(world, body, place);
    hands.Update({ at({ -0.5f, 0.5f, -0.6f }, 0.9f), at(far, 0) }, slots3, held, handSlots, accepts);
    requests = hands.Update({ at({ -0.5f, 0.5f, -0.6f }, 0.9f, false), at(far, 0) }, slots3, held, handSlots, accepts);
    requests = hands.Update({ at({ -0.5f, 0.5f, -0.6f }, 0.1f, false), at(far, 0) }, slots3, held, handSlots, accepts);
    Require(requests.empty(), "letting go while untracked neither drops nor stows");
    requests = hands.Update({ at({ -0.5f, 0.5f, -0.6f }, 0.9f), at(far, 0) }, slots3, held, handSlots, accepts);
    requests = hands.Update({ at({ -0.5f, 0.5f, -0.6f }, 0.1f), at(far, 0) }, slots3, held, handSlots, accepts);
    Require(requests.size() == 1 && requests[0].kind == ItemRequest::Kind::drop && requests[0].item == knife && requests[0].hand == 0,
            "letting go away from the body drops it");
    // The hatchet does not fit the sheath: holding it, the sheath is no candidate.
    Require(!accepts(hatchet, { ItemWorld::ItemContainer(beltId), "sheath" }), "the sheath refuses the hatchet");

    // ---- Desktop -----------------------------------------------------------------------------------------------
    world.Move(knife, 0, { ItemWorld::ItemContainer(beltId), "sheath" }, error);
    auto quick = QuickSlot(world, body, 1, 1);
    Require(quick && quick->item == hatchet && quick->to == (Location{ body, "right" }), "key 1 draws the hatchet");
    world.Move(hatchet, 0, { body, "right" }, error);
    quick = QuickSlot(world, body, 1, 1);
    Require(quick && quick->item == hatchet && quick->to == (Location{ body, "hip_r" }), "key 1 again puts it back");
    Require(!QuickSlot(world, body, 4, 1), "an unassigned key does nothing");
    const auto holster = Holster(world, body, 1);
    Require(holster && holster->to == (Location{ body, "hip_r" }), "holster returns to the quick slot first");
    const auto rock = world.Create("rock", 1, { body, "left" }, error);
    Require(rock != 0 && !Holster(world, body, 0), "nothing to holster a rock in");
    // A quick slot on a worn item (the belt's sheath) answers its key like the body's own.
    world.Move(hatchet, 0, { body, "hip_r" }, error);
    world.Destroy(rock);
    quick = QuickSlot(world, body, 2, 1);
    Require(quick && quick->item == knife && quick->to == (Location{ body, "right" }), "key 2 draws the knife from the belt's sheath");
    world.Move(knife, 0, { body, "right" }, error);
    const auto sheathe = Holster(world, body, 1);
    Require(sheathe && sheathe->to == (Location{ ItemWorld::ItemContainer(beltId), "sheath" }), "holster puts the knife back in the sheath");

    // ---- Worn garments (docs/EQUIPMENT.md, "Worn garments") -----------------------------------------------------
    {
        ItemWorld clothes;
        Require(clothes.DefineCatalog(juce::JSON::parse(R"({"items":[{"id":"shirt","fits":["torso"],"object":"Shirt",
            "garment":{"layers":[{"source":"suit","joints":["spine","upperarm"],"exclude":["hand"],"offset":0.01,"material":"M_Wool"}]}}]})"), error),
                "a definition with a garment");
        Require(clothes.FindDefinition("shirt") != nullptr && !clothes.FindDefinition("shirt")->garment.isVoid(), "garment kept on the definition");
        Require(ItemWorld::DefinitionJson(*clothes.FindDefinition("shirt")).getProperty("garment", {}).isObject(), "garment in the definition json");
        ItemWorld bad;
        Require(!bad.DefineCatalog(juce::JSON::parse(R"({"items":[{"id":"x","garment":{"layers":[]}}]})"), error), "a garment needs layers");
        const auto torsoSpec = ItemWorld::ParseSpec(juce::JSON::parse(R"({"storage":false,"slots":[{"name":"torso","kind":"torso","role":"equipped"}]})"), error);
        Require(torsoSpec && clothes.AttachContainer("wearer", *torsoSpec, error), "a body with a socketless clothing slot");
        const auto shirt = clothes.Create("shirt", 1, { ItemWorld::EntityContainer("wearer"), "torso" }, error);
        Require(shirt != 0 && !clothes.AttachmentOf(shirt), "a socketless worn item has no socket attachment");
        const auto worn = clothes.AttachmentOf(shirt, true);
        Require(worn && worn->entity == "wearer" && worn->socket.isEmpty() && !worn->held, "but it is worn by its character");

        using ce::character::GarmentLayer;
        GarmentLayer layer;
        Require(ce::character::ParseGarmentLayer(juce::JSON::parse(R"({"source":"suit","joints":["spine"],"offset":0.02,"uvScale":2})"), layer, error)
                && layer.source == "suit" && Near(layer.offset, 0.02f) && Near(layer.uvScale, 2.0f) && Near(layer.minWeight, 0.5f), "layer fields");
        Require(!ce::character::ParseGarmentLayer(juce::JSON::parse(R"({"source":"suit","joints":[]})"), layer, error), "a layer needs joints");
        Require(!ce::character::ParseGarmentLayer(juce::JSON::parse(R"({"source":"suit","joints":["spine"],"offset":0.5})"), layer, error), "offset out of range");
        ce::character::ParseGarmentLayer(juce::JSON::parse(R"({"source":"suit","joints":["spine"],"exclude":["hand"],"offset":0.01,"uvScale":2})"), layer, error);

        // Two quads side by side: the left on spine_01 (joint 0), the right on hand_l (joint 1). Two vertices on the shared
        // edge are a UV seam: the same point twice with different normals.
        const auto vertex = [](float x, float y, float nz, float nx, int bone) {
            ce::Vertex v{};
            v.position[0] = x; v.position[1] = y; v.position[2] = 0.0f;
            const float l = std::sqrt(nx * nx + nz * nz);
            v.normal[0] = nx / l; v.normal[1] = 0.0f; v.normal[2] = nz / l;
            v.uv[0] = x; v.uv[1] = y;
            v.boneIndices[0] = static_cast<float>(bone); v.boneWeights[0] = 1.0f;
            return v;
        };
        std::vector<ce::Vertex> source{ vertex(0, 0, 1, 0, 0), vertex(1, 0, 1, 0.3f, 0), vertex(1, 1, 1, 0.3f, 0), vertex(0, 1, 1, 0, 0),
                                        vertex(1, 0, 1, -0.3f, 0), vertex(2, 0, 1, 0, 1), vertex(2, 1, 1, 0, 1), vertex(1, 1, 1, -0.3f, 0) };
        std::vector<unsigned int> triangles{ 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
        juce::StringArray joints{ "spine_01", "hand_l" };
        std::vector<ce::Vertex> outVertices;
        std::vector<unsigned int> outIndices;
        Require(ce::character::BuildGarmentSurface(source, triangles, joints, layer, 1.0f, outVertices, outIndices), "a garment surface is built");
        Require(outIndices.size() == 6 && outVertices.size() == 4, "only the triangles the joints carry, compacted");
        bool pushed = true, weights = true, uvs = true;
        for (const auto& v : outVertices) {
            pushed = pushed && Near(v.position[2], 0.01f, 1e-4f);
            weights = weights && Near(v.boneWeights[0], 1.0f) && Near(v.boneIndices[0], 0.0f);
            uvs = uvs && Near(v.uv[0], v.position[0] * 2.0f, 1e-3f);
        }
        Require(pushed, "pushed out along the normals by the offset");
        Require(weights, "bone weights kept, so it is skinned like its source");
        Require(uvs, "uv scale applied");
        // The seam: the right quad on spine too, so both copies of the shared edge are taken; they must land on one point.
        source[5].boneIndices[0] = source[6].boneIndices[0] = 0.0f;
        Require(ce::character::BuildGarmentSurface(source, triangles, joints, layer, 1.0f, outVertices, outIndices) && outVertices.size() == 8,
                "both quads when both are carried");
        Require(Near(outVertices[1].position[0], outVertices[4].position[0], 1e-5f) && Near(outVertices[1].position[2], outVertices[4].position[2], 1e-5f),
                "a uv seam stays closed: both copies of a point move along one normal");
        layer.joints = { "pelvis" };
        Require(!ce::character::BuildGarmentSurface(source, triangles, joints, layer, 1.0f, outVertices, outIndices), "nothing covered, nothing built");
    }

    // ---- Desktop pickup and the inventory actions -------------------------------------------------------------------
    {
        ItemWorld w;
        Require(w.DefineCatalog(juce::JSON::parse(R"({"items":[
            {"id":"apple","fits":["hand"],"object":"Apple"},
            {"id":"coat","fits":["outer"],"object":"Coat"},
            {"id":"pack","fits":["back"],"object":"Pack","container":{"storage":true,"slots":[]}}]})"), error), "inventory catalog");
        const auto bodySpec = ItemWorld::ParseSpec(juce::JSON::parse(R"({"storage":false,"slots":[
            {"name":"left","kind":"hand","role":"held","socket":"hand_l"},{"name":"right","kind":"hand","role":"held","socket":"hand_r"},
            {"name":"outer","kind":"outer","role":"equipped"},{"name":"back","kind":"back","role":"equipped","socket":"back"}]})"), error);
        Require(bodySpec && w.AttachContainer("me", *bodySpec, error), "inventory body");
        const auto me = ItemWorld::EntityContainer("me");
        const auto apple = w.Create("apple", 1, { ItemWorld::WorldPlace("a1"), "" }, error);
        const auto apple2 = w.Create("apple", 1, { ItemWorld::WorldPlace("a2"), "" }, error);
        const auto apple3 = w.Create("apple", 1, { ItemWorld::WorldPlace("a3"), "" }, error);
        const auto coat = w.Create("coat", 1, { ItemWorld::WorldPlace("c1"), "" }, error);
        const auto pack = w.Create("pack", 1, { ItemWorld::WorldPlace("p1"), "" }, error);
        auto r = PickUp(w, me, apple);
        Require(r && r->to == (Location{ me, "right" }) && r->hand == 1, "pick up into the right hand");
        w.Move(apple, 0, r->to, error);
        r = PickUp(w, me, apple2);
        Require(r && r->to == (Location{ me, "left" }), "then the left hand");
        w.Move(apple2, 0, r->to, error);
        r = PickUp(w, me, coat);
        Require(r && r->to == (Location{ me, "outer" }), "a coat no hand takes is put on");
        r = PickUp(w, me, apple3);
        Require(!r, "hands full and nowhere to store: nothing");
        r = PickUp(w, me, pack);
        Require(r && r->to == (Location{ me, "back" }), "a pack goes on the back");
        w.Move(pack, 0, r->to, error);
        r = PickUp(w, me, apple3);
        Require(r && r->to == (Location{ ItemWorld::ItemContainer(pack), "" }), "with a pack on, into the pack");
        Require(!PickUp(w, me, apple), "only items lying in the world are picked up");
        r = Stow(w, me, apple);
        Require(r && r->to == (Location{ ItemWorld::ItemContainer(pack), "" }), "stow from the hand into the pack");
        w.Move(apple, 0, r->to, error);
        w.Move(coat, 0, { ItemWorld::ItemContainer(pack), "" }, error);
        r = Wear(w, me, coat);
        Require(r && r->to == (Location{ me, "outer" }), "wear the coat from the pack");
        Require(!Wear(w, me, apple), "an apple is not worn");
        w.Move(coat, 0, r->to, error);
        const auto carried = Carried(w, me);
        Require(carried.size() == 4 && carried[0].item == apple2 && carried[0].role == "held", "carried: hands first");
        Require(carried[1].role == "equipped" && carried[2].role == "equipped" && carried[3].item == apple && carried[3].role == "stored",
                "then worn, then what is in the pack");
        Require(!Stow(w, me, pack), "a pack is not stowed inside itself");
        ItemWorld pw;
        pw.DefineCatalog(juce::JSON::parse(R"({"items":[{"id":"coin","fits":["pocket","hand"],"object":"Coin"}]})"), error);
        const auto pocketSpec = ItemWorld::ParseSpec(juce::JSON::parse(R"({"storage":false,"slots":[
            {"name":"right","kind":"hand","role":"held","socket":"hand_r"},{"name":"pockets","kind":"pocket","role":"stored"}]})"), error);
        pw.AttachContainer("you", *pocketSpec, error);
        const auto coin = pw.Create("coin", 1, { ItemWorld::EntityContainer("you"), "right" }, error);
        const auto pocketed = Stow(pw, ItemWorld::EntityContainer("you"), coin);
        Require(pocketed && pocketed->to.slot == "pockets", "stow into a stored slot (pockets)");
    }

    std::cout << "EquipmentSmoke " << passed << "/" << (passed + failed) << "\n";
    return failed == 0 ? 0 : 1;
}
