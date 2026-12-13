#include "GameUiSession.h"
#include "VR/GameplayVrDemo.h"
#include "Assets/EngineAssetPack.h"
#include "Frust/PodCatalog.h"
#include "Scene/EngineSceneSerializer.h"

namespace ce::gameui
{
namespace
{
Node widget(String id,String kind,int x,int y,int width,int height,String label={},String parent={})
{
    auto values=defaultProperties(kind);
    put(values,"x",x); put(values,"y",y); put(values,"width",width); put(values,"height",height);
    put(values,"text",label);
    return {std::move(id),std::move(parent),std::move(kind),{},std::move(values),{}, {}};
}
var binding(String key,String type,bool write=false,String conversion={})
{
    auto value=object();
    put(value,"source",key); put(value,"type",type); put(value,"write",write);
    if (conversion.isNotEmpty()) put(value,"conversion",conversion);
    return value;
}
}

Definition demonstration(bool immersive)
{
    Definition d;
    d.script=immersive ? "ui/vr-demo.frust" : "ui/demo.frust";
    auto dark=object(), action=object(), hover=object(), pressed=object(), muted=object();
    put(dark,"foreground","eef5fa"); put(dark,"fontSize",17); put(dark,"radii",10);
    put(action,"background","23557c"); put(action,"foreground","f8fdff"); put(action,"border","5085a8");
    put(hover,"background","346a94");
    put(pressed,"background","1d3f5a");
    put(action,"hovered",hover); put(action,"pressed",pressed);
    put(muted,"fontSize",14); put(muted,"foreground","a2b6ca");
    put(d.styles,"default",dark); put(d.styles,"action",action); put(d.styles,"muted",muted);
    put(d.classes,"button","action");
    auto composite=widget("value","label",0,0,180,36,"Signal");
    composite.style="muted";
    put(composite.properties,"left",8);
    put(composite.properties,"right",8);
    d.composites["signal-card"]={composite};

    Interface main;
    main.id="main"; main.layer=10;
    auto panel=widget("menu","panel",48,72,315,205);
    put(panel.properties,"background","ed142534"); put(panel.properties,"border","3c596f");
    auto title=widget("title","label",20,16,264,34,"Djehuti Interface Lab","menu");
    put(title.properties,"fontSize",23);
    auto open=widget("settings","button",24,76,260,42,"Settings","menu");
    put(open.events,"activate","open_settings");
    put(open.properties,"tooltip","Open the local settings dialog");
    auto send=widget("send","button",24,129,260,42,"Send Gameplay Request","menu");
    put(send.properties,"request","push"); put(send.properties,"target","shared");
    main.nodes={panel,title,open,send};

    Interface hud;
    hud.id="hud"; hud.mode="hud"; hud.layer=5;
    auto status=widget("signal","signal-card",0,0,200,40);
    put(status.properties,"background","ed142534");
    put(status.properties,"right",18); put(status.properties,"top",18);
    auto statusLabel=object();
    auto override=object();
    put(statusLabel,"text","Live session");
    put(override,"value",statusLabel);
    put(status.properties,"overrides",override);
    auto value=widget("score","label",0,0,182,38,"Waiting for gameplay");
    put(value.properties,"right",18); put(value.properties,"top",62);
    put(value.bindings,"text",binding("published.total","number",false,"text"));
    hud.nodes={status,value};

    Interface dialog;
    dialog.id="settings"; dialog.layer=20; dialog.automatic=false;
    auto modal=widget("dialog","dialog",240,90,390,292,"Settings");
    put(modal.properties,"background","f51b2c3b");
    auto input=widget("name","input",25,45,325,34,"","dialog");
    put(input.bindings,"text",binding("profile","text",true));
    auto slider=widget("sensitivity","slider",25,90,325,34,"Sensitivity","dialog");
    put(slider.bindings,"value",binding("sensitivity","number",true));
    auto options=widget("rows","list",25,135,325,91,"","dialog");
    auto close=widget("close","button",25,239,144,35,"Done","dialog");
    put(close.events,"activate","close_settings");
    dialog.nodes={modal,input,slider,options,close};

    Interface world;
    world.id="world"; world.mode="world"; world.extent={480,220};
    world.plane={{-1.25,2.2,-3.0},{2.5,0,0},{0,-1.15,0}};
    auto display=widget("plate","panel",0,0,480,220);
    put(display.properties,"background","f2172634"); put(display.properties,"border","5e9ac1");
    auto worldLabel=widget("note","label",24,20,432,45,"World console","plate");
    put(worldLabel.properties,"fontSize",24);
    auto worldButton=widget("switch","toggle",24,82,432,52,"Local indicator","plate");
    put(worldButton.events,"change","world_switch");
    auto signal=widget("signal","label",24,155,432,45,"Standby","plate");
    put(signal.bindings,"text",binding("indicator","text"));
    world.nodes={display,worldLabel,worldButton,signal};
    d.interfaces={main,hud,dialog,world};
    if (immersive) {
        auto& vrHud=d.interfaces[1];
        vrHud.vrAttachment="player"; vrHud.vrInteractive=false;
        vrHud.plane={{-.4,2.15,-1.45},{.8,0,0},{0,-.45,0}};
        Interface controller;
        controller.id="wrist"; controller.mode="world"; controller.extent={270,105};
        controller.vrAttachment="left"; controller.vrInteractive=false;
        controller.plane={{-.16,.085,-.27},{.32,0,0},{0,-.125,0}};
        controller.nodes={widget("help","label",0,0,270,105,"Grip to grab")};
        put(controller.nodes.front().properties,"background","f2172634");
        d.interfaces.push_back(std::move(controller));
    }
    return d;
}
void localizeDemonstration(Definition& definition)
{
    for (auto& canvas : definition.interfaces) {
        if (canvas.id!="main") continue;
        for (auto& node : canvas.nodes) {
            if (node.id=="menu") put(node.properties,"height",262);
            if (node.id=="title") put(node.properties,"text","@demo.title");
            if (node.id=="settings") { put(node.properties,"text","@demo.settings"); put(node.properties,"tooltip","@demo.settings.tip"); }
            if (node.id=="send") put(node.properties,"text","@demo.send");
        }
        auto english=widget("language-en","button",24,182,125,42,"@language.en","menu");
        put(english.events,"activate","engine.language.en");
        auto german=widget("language-de","button",159,182,125,42,"@language.de","menu");
        put(german.events,"activate","engine.language.de");
        canvas.nodes.push_back(english);
        canvas.nodes.push_back(german);
    }
}

localization::StringTable demonstrationStrings()
{
    localization::StringTable table;
    String error;
    // JSON escapes, so the fixture also shows characters outside ASCII.
    const auto json=String::fromUTF8(R"({"defaultLanguage":"en","languages":[{"code":"en","name":"English"},{"code":"de","name":"Deutsch"}],
        "strings":{"demo.title":{"en":"Djehuti Interface Lab","de":"Djehuti Oberfl\u00e4chenlabor"},
                   "demo.settings":{"en":"Settings","de":"Einstellungen"},
                   "demo.settings.tip":{"en":"Open the local settings dialog","de":"Lokale Einstellungen \u00f6ffnen"},
                   "demo.send":{"en":"Send Gameplay Request","de":"Spielanfrage senden"},
                   "language.en":{"en":"English","de":"English"},
                   "language.de":{"en":"Deutsch","de":"Deutsch"}}})");
    if (!table.Parse(json,error)) jassertfalse;
    return table;
}

String demonstrationScript(bool immersive)
{
    const String base=R"frust(manifest "{\"name\":\"game-ui-demonstration\",\"version\":\"1.0.0\",\"intendedApplications\":[\"creation-engine\"]}";
extern fn engine_ui_call(operation: String, args: String) -> String;
extern fn engine_ui_event() -> String;

pub fn on_ui_open(frame: i64) -> i64 = {
    engine_ui_call("state.write", "{\"key\":\"profile\",\"value\":\"Player\"}");
    engine_ui_call("state.write", "{\"key\":\"sensitivity\",\"value\":0.55}");
    engine_ui_call("state.write", "{\"key\":\"indicator\",\"value\":\"Standby\"}");
    frame
}
pub fn open_settings(frame: i64) -> i64 = {
    engine_ui_call("instantiate", "{\"definition\":\"settings\",\"instance\":\"settings\"}");
    engine_ui_call("show", "{\"instance\":\"settings\",\"visible\":true}");
    engine_ui_call("options", "{\"instance\":\"settings\",\"component\":\"rows\",\"value\":\"Render scale\\nContrast\\nText size\\nTooltips\\nPointer feedback\\nNavigation\"}");
    frame
}
pub fn close_settings(frame: i64) -> i64 = {
    engine_ui_call("show", "{\"instance\":\"settings\",\"visible\":false}");
    frame
}
pub fn world_switch(frame: i64) -> i64 = {
    engine_ui_call("state.write", "{\"key\":\"indicator\",\"value\":\"Input received\"}");
    frame
}
)frust";
    if (!immersive) return base;
    return base+R"frust(
extern fn engine_vr_call(operation: String, args: String) -> String;
pub fn on_vr_interaction(frame: i64) -> i64 = {
    engine_vr_call("haptic", "{\"hand\":0,\"amplitude\":0.23,\"seconds\":0.045}");
    frame
}
)frust";
}
}

namespace ce::vr
{
namespace
{
constexpr auto sceneXml=R"xml(<CreationEngineScene>
  <Entities>
    <Entity id="1" instanceId="pilot-a" name="Player A" possessionPlayerSlotId="player-1">
      <Transform posX="-1.5" posY="0.5" />
    </Entity>
    <Entity id="2" instanceId="pilot-b" name="Player B" possessionPlayerSlotId="player-2">
      <Transform posX="1.5" posY="0.5" />
    </Entity>
    <Entity id="3" instanceId="shared" name="Interaction block" meshAssetId="Cube" meshPackId="ENGINE_PACK_ID" meshPackVersion="ENGINE_PACK_VERSION">
      <Transform posY="0.44" posZ="-2" scaleX="0.8" scaleY="0.8" scaleZ="0.8" />
      <RigidBody motionType="2" mass="1.0" />
      <Collider shape="0" halfExtentX="0.4" halfExtentY="0.4" halfExtentZ="0.4" />
      <Behaviors><Behavior podId="openxr-gameplay-demo" /></Behaviors>
    </Entity>
    <Entity id="4" instanceId="ground" name="Practice floor" meshAssetId="Cube" meshPackId="ENGINE_PACK_ID" meshPackVersion="ENGINE_PACK_VERSION">
      <Transform posY="-0.25" scaleX="12" scaleY="0.5" scaleZ="14" />
      <RigidBody motionType="0" />
      <Collider shape="0" halfExtentX="6" halfExtentY="0.25" halfExtentZ="7" />
    </Entity>
    <Entity id="5" instanceId="floor-b" name="Secondary floor" meshAssetId="Cube" meshPackId="ENGINE_PACK_ID" meshPackVersion="ENGINE_PACK_VERSION">
      <Transform posY="-0.25" posZ="-14" scaleX="12" scaleY="0.5" scaleZ="14" />
      <RigidBody motionType="0" />
      <Collider shape="0" halfExtentX="6" halfExtentY="0.25" halfExtentZ="7" />
    </Entity>
  </Entities>
</CreationEngineScene>)xml";

constexpr auto behavior=R"frust(manifest "{\"name\":\"openxr-gameplay-demo\",\"version\":\"1.0.0\",\"intendedApplications\":[\"creation-engine\"]}";
extern fn engine_current_object_entity() -> i64;
extern fn pod_get_variable_int(entity: i64, pod: String, key: String) -> i64;
extern fn pod_set_variable_int(entity: i64, pod: String, key: String, value: i64) -> i64;
extern fn engine_gameplay_publish_int(key: String, value: i64) -> bool;
extern fn engine_gameplay_read_int(key: String) -> i64;
extern fn engine_gameplay_write_int(key: String, value: i64) -> bool;
extern fn engine_runtime_entity_create(name: String, x: f64, y: f64, z: f64, behavior: String) -> String;
extern fn engine_geometry_begin(id: String, kind: i64, material: String) -> bool;
extern fn engine_geometry_vertex(x: f64, y: f64, z: f64, nx: f64, ny: f64, nz: f64, u: f64, v: f64) -> bool;
extern fn engine_geometry_index(index: i64) -> bool;
extern fn engine_geometry_finish(commit: bool) -> bool;

fn quad(id: String, kind: i64, side: f64, y: f64, depth: f64) -> bool = {
    engine_geometry_begin(id, kind, "");
    engine_geometry_vertex(-side, y, -depth, 0.0, 1.0, 0.0, 0.0, 0.0);
    engine_geometry_vertex(-side, y, depth, 0.0, 1.0, 0.0, 0.0, 1.0);
    engine_geometry_vertex(side, y, depth, 0.0, 1.0, 0.0, 1.0, 1.0);
    engine_geometry_vertex(side, y, -depth, 0.0, 1.0, 0.0, 1.0, 0.0);
    engine_geometry_index(0); engine_geometry_index(1); engine_geometry_index(2);
    engine_geometry_index(0); engine_geometry_index(2); engine_geometry_index(3);
    engine_geometry_finish(true)
}

pub fn on_tick(tick: i64) -> i64 = {
    let entity=engine_current_object_entity();
    if pod_get_variable_int(entity, "openxr-gameplay-demo", "ready") == 0 {
        let pad = engine_runtime_entity_create("demonstration-pad", -2.5, 0.16, -1.5, "");
        quad(pad, 0, 0.95, 0.0, 0.95);
        quad(pad, 1, 0.95, 0.0, 0.95);
        pod_set_variable_int(entity, "openxr-gameplay-demo", "ready", 1)
    } else { 0 };
    tick
}

pub fn on_gameplay_request(tick: i64) -> i64 = {
    let total = engine_gameplay_read_int("total") + 1;
    engine_gameplay_write_int("total", total);
    engine_gameplay_publish_int("total", total);
    tick
}
)frust";
}

juce::String GameplayLabScene()
{
    return juce::String(sceneXml).replace("ENGINE_PACK_ID",assets::EngineAssetPack::packId)
        .replace("ENGINE_PACK_VERSION",assets::EngineAssetPack::version);
}
juce::String GameplayLabBehavior() { return behavior; }

bool InstallDemo(creation::assets::ProjectSession& session,project::GameDocumentInfo& game,
                 project::SceneDocumentInfo& demoScene,juce::String& error)
{
    using Documents=project::EngineGameDocumentStore;
    bool succeeded=Documents::createGame(session,"OpenXR Gameplay Lab",game,demoScene,error);
    if (!succeeded) return false;
    game.vr.presentation=engine::vr::Presentation::both;
    game.vr.replicateTracking=true;
    game.playerSlots.add({"player-2","Player 2",{}, {}, {}, {}});
    engine::World world;
    if (!scene::EngineSceneSerializer::restoreScene(world,juce::ValueTree::fromXml(GameplayLabScene()))) {
        error="The OpenXR demo scene could not be read.";
        return false;
    }
    if (!Documents::saveScene(session,game,demoScene,world,error)) return false;

    gameui::Definition ui;
    gameui::ProjectUi uiStore(session,game);
    if (!uiStore.installDemo(ui,error,true) || !uiStore.save(ui,error)) return false;
    frust::PodCatalog pods;
    if (!pods.LoadAll(session,error)) return false;
    if (!pods.Contains("openxr-gameplay-demo")) {
        pods.GetOrCreateSource("openxr-gameplay-demo",frust::PodKind::Behavior)=behavior;
        if (!pods.Save(session,"openxr-gameplay-demo",error)) return false;
    }
    juce::Array<project::GameDocumentInfo> games;
    if (!Documents::loadGames(session,games,error)) return false;
    for (auto& existing : games)
        if (existing.id==game.id) existing=game;
    return Documents::saveGames(session,games,error) && session.commit(error);
}
}
