#include "GameUi/GameUi.h"
#include <cassert>
#include <chrono>
#include <iostream>

int main()
{
    using namespace ce::gameui;
    juce::String error;
    Definition definition;
    const auto json=R"({
        "version":1,
        "styles":{"default":{"foreground":"abcdef"},"accent":{"background":"112233"}},
        "classes":{"button":"accent"},
        "composites":{"card":[{"id":"title","kind":"label","properties":{"left":3,"right":3,"height":20,"text":"Default"}}]},
        "interfaces":[{"id":"main","extent":[1000,600],"nodes":[
            {"id":"container","kind":"panel","properties":{"width":440,"height":300,"padding":10,"layout":"vertical"}},
            {"id":"st","parent":"container","kind":"button","properties":{"width":200,"height":38,"text":"Action","request":"use","target":"probe"},
                "events":{"activate":"handle"}},
            {"id":"bar","parent":"container","kind":"progress","properties":{"width":240,"height":25},
                "bindings":{"value":{"source":"published.work","type":"number"}}},
            {"id":"input","parent":"container","kind":"input","properties":{"width":240,"height":35},
                "bindings":{"text":{"source":"name","type":"text","write":true}}},
            {"id":"a","kind":"card","properties":{"x":20,"y":400,"width":120,"height":60,
                "overrides":{"title":{"text":"First"}}}},
            {"id":"b","kind":"card","properties":{"x":180,"y":400,"width":120,"height":60}}
        ]}]
    })";
    assert(decode(json,definition,error));
    Definition roundtrip;
    assert(decode(encode(definition),roundtrip,error));
    {   // One repeated component ID rejects the package, and the error names the canvas and the ID.
        Definition repeated;
        String why;
        assert(!decode(R"({"version":1,"interfaces":[{"id":"console","extent":[400,200],"nodes":[
            {"id":"dec_2","kind":"button"},{"id":"dec_2","kind":"button"}]}]})",repeated,why));
        assert(why=="Canvas console: Repeated component ID dec_2");
    }
    Runtime ui;
    assert(ui.load(roundtrip,error));
    auto* main=ui.find("main");
    assert(main && main->find("a.title") && main->find("b.title"));
    assert(text(main->find("a.title")->properties,"text")=="First");
    assert(text(main->find("b.title")->properties,"text")=="Default");
    assert(text(main->style(*main->find("st")),"background")=="112233");
    assert(ui.putValue("name","Test"));
    auto published=object();
    put(published,"work",0.75);
    ui.setPublished(published);
    assert(!ui.putValue("published.work",1));
    ui.update();
    assert(number(main->find("bar")->properties,"value")==0.75);
    assert(main->boxes().at(1).rect.x==10 && main->boxes().at(2).rect.y==54);
    assert(main->setFocus("input") && main->blocksGameplay());
    auto event=[&](const Event& e){ui.emit(e);};
    assert(main->type(" UI",event));
    assert(ui.value("name").toString()=="Test UI");
    assert(!main->set("bar","value","bad"));
    int events=0, requests=0;
    var lastArgs;
    ui.setHandler([&](const auto& name,const auto& e) { assert(name=="handle" && e.component=="st"); ++events; });
    ui.setRequest([&](const auto& name,const auto& target,const auto& args) {
        assert(name=="use" && target=="probe");
        lastArgs=args;
        ++requests;
        return !args.isVoid();
    });
    assert(main->pointer(Pointer::down,{40,24},0,event));
    assert(main->pointer(Pointer::up,{40,24},0,event));
    assert(events==1 && requests==1 && lastArgs.isVoid() && number(ui.inspect(),"submitted")==0);
    juce::Array<var> typedArgs;
    typedArgs.add(var(static_cast<juce::int64>(42)));
    typedArgs.add(var(23.5));
    typedArgs.add(var(true));
    typedArgs.add(var("alpine"));
    assert(ui.submit("use","probe",var(typedArgs)));
    assert(requests==2 && lastArgs.isArray() && lastArgs.getArray()->size()==4);
    assert(!ui.submit("use","probe",var(123))); // non-array arguments rejected
    // Dynamic $event.value / $event.int / $state.<key> substitution on slider change
    Definition sliderDef;
    assert(decode(R"({"version":1,"interfaces":[{"id":"panel","extent":[400,200],"nodes":[
        {"id":"sl","kind":"slider","properties":{"x":0,"y":0,"width":200,"height":30,"minimum":10,"maximum":90,"value":50,
            "request":"set_val","target":"console","arguments":[3,"$event.int","$event.value","$state.name"]}}
    ]}]})",sliderDef,error));
    Runtime sliderUi;
    assert(sliderUi.load(sliderDef,error));
    assert(sliderUi.putValue("name","Ocean"));
    var sliderArgs;
    sliderUi.setRequest([&](const auto& name,const auto& target,const auto& args) {
        assert(name=="set_val" && target=="console");
        sliderArgs=args;
        return true;
    });
    auto* sp=sliderUi.find("panel");
    sp->pointer(Pointer::down,{150,15},0,[&](const Event& e){ sliderUi.emit(e); });
    sp->pointer(Pointer::up,{150,15},0,[&](const Event& e){ sliderUi.emit(e); });
    assert(sliderArgs.isArray() && sliderArgs.getArray()->size()==4);
    assert(static_cast<juce::int64>((*sliderArgs.getArray())[0])==3);
    assert(static_cast<juce::int64>((*sliderArgs.getArray())[1])==70);
    assert(std::abs(static_cast<double>((*sliderArgs.getArray())[2])-70.0)<0.01);
    assert((*sliderArgs.getArray())[3].toString()=="Ocean");
    auto copy=ui.instantiate("main","independent");
    assert(copy=="independent" && ui.find(copy)->set("a.title","text","Changed"));
    assert(text(main->find("a.title")->properties,"text")=="First");
    assert(main->destroy("container") && !main->find("st"));
    assert(main->create({"created","a","label",{},defaultProperties("label"),{}, {}}));
    const Plane plane{{2,3,0},{2,0,0},{0,-2,0}};
    auto p=plane.intersect({3,2,5},{0,0,-1},{400,200});
    assert(p && p->x==200 && p->y==100);
    assert(!plane.intersect({3,2,5},{0,0,1},{400,200}));
    const auto display=Placement::fit({0,0,1920,1080},{1000,600});
    p=display.toCanvas({960,540});
    assert(p && p->x==500 && p->y==300);
    const auto start=std::chrono::steady_clock::now();
    for (int i=0;i<500;++i) {
        const auto id=ui.instantiate("main","cycle");
        assert(id=="cycle");
        ui.update();
        assert(ui.destroy(id));
    }
    const auto microseconds=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    assert(get(ui.inspect(),"instances").getArray()->size()==2);
    std::cout << "500 independent instantiation/layout/destruction cycles with 8 components: " << microseconds << " us\n";

    Definition controls;
    assert(decode(R"({
        "version":1,"interfaces":[{"id":"controls","nodes":[
            {"id":"first","kind":"radio","properties":{"x":10,"y":10,"width":110,"height":32,"group":"options","checked":true}},
            {"id":"second","kind":"radio","properties":{"x":130,"y":10,"width":110,"height":32,"group":"options"}},
            {"id":"drop","kind":"dropdown","properties":{"x":10,"y":75,"width":200,"height":32,"items":["A","B","C"]}},
            {"id":"level","kind":"slider","properties":{"x":10,"y":275,"width":200,"height":30,"minimum":5,"maximum":10}},
            {"id":"toggle","kind":"checkbox","properties":{"x":235,"y":75,"width":130,"height":32}}
        ]}]})",controls,error));
    Runtime test;
    assert(test.load(controls,error));
    auto* form=test.find("controls");
    const auto ignored=[](const Event&){};
    const auto click=[&](Point where) {
        form->pointer(Pointer::down,where,0,ignored);
        form->pointer(Pointer::up,where,0,ignored);
    };
    click({150,20});
    assert(!flag(form->find("first")->properties,"checked") && flag(form->find("second")->properties,"checked"));
    click({40,87});
    assert(form->popup()=="drop" && form->popupBounds()->contains({40,155}));
    click({40,155});
    assert(number(form->find("drop")->properties,"selectedIndex")==1 && form->popup().isEmpty());
    click({110,286});
    assert(number(form->find("level")->properties,"value")==7.5);
    click({291,87});
    assert(flag(form->find("toggle")->properties,"checked"));
    assert(form->key(Key::next,ignored));
    assert(form->focus()=="first");

    // Private player state arrives as arrays and is read element by element; items drag onto drop targets.
    Definition slots;
    assert(decode(R"({"version":1,"interfaces":[{"id":"bag","extent":[400,200],"nodes":[
        {"id":"item","kind":"button","properties":{"x":10,"y":10,"width":50,"height":50,"dragPayload":"sword"},
            "bindings":{"text":{"source":"published.my_inventory.0","type":"text"}}},
        {"id":"slot","kind":"panel","properties":{"x":200,"y":10,"width":80,"height":80,"dropTarget":true},"events":{"drop":"on_drop"}},
        {"id":"plain","kind":"panel","properties":{"x":300,"y":100,"width":50,"height":50}}
    ]}]})",slots,error));
    Runtime bag;
    assert(bag.load(slots,error));
    auto inventory=object();
    juce::Array<juce::var> counts;
    counts.add(juce::var(7)); counts.add(juce::var(3));
    put(inventory,"my_inventory",juce::var(counts));
    bag.setPublished(inventory);
    assert(bag.value("published.my_inventory.0")==juce::var(7) && bag.value("published.my_inventory.1")==juce::var(3)
        && bag.value("published.my_inventory.length")==juce::var(2));
    auto* pack=bag.find("bag");
    int drops=0;
    String dropSource, dropPayload;
    bag.setHandler([&](const auto& name,const auto& e) {
        if (name!="on_drop") return;
        ++drops; assert(e.component=="slot");
        dropSource=text(e.value,"source"); dropPayload=text(e.value,"payload");
    });
    const auto deliver=[&](const Event& e){ bag.emit(e); };
    pack->pointer(Pointer::down,{20,20},0,deliver);
    pack->pointer(Pointer::move,{240,40},0,deliver);
    pack->pointer(Pointer::up,{240,40},0,deliver);
    assert(drops==1 && dropSource=="item" && dropPayload=="sword");
    pack->pointer(Pointer::down,{20,20},0,deliver);
    pack->pointer(Pointer::up,{320,120},0,deliver);   // released over a node that is not a drop target
    pack->pointer(Pointer::down,{20,20},0,deliver);
    pack->pointer(Pointer::up,{20,20},0,deliver);     // released where it was picked up
    assert(drops==1);
}
