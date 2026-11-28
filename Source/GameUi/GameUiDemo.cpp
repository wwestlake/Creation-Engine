#include "GameUiSession.h"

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

Definition demonstration()
{
    Definition d;
    d.script="ui/demo.frust";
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
    return d;
}
String demonstrationScript()
{
    return R"frust(manifest "{\"name\":\"game-ui-demonstration\",\"version\":\"1.0.0\",\"intendedApplications\":[\"creation-engine\"]}";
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
}
}
