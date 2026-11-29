#pragma once
#include "engine/vr_gameplay.h"
#include <juce_data_structures/juce_data_structures.h>

namespace ce::vr
{
inline engine::vr::GameplaySettings ReadSettings(const juce::ValueTree& node)
{
    using namespace engine::vr;
    GameplaySettings output;
    const auto token=[&](const char* name){return node.getProperty(name).toString();};
    const auto boolean=[&](const char* name,bool value){return static_cast<bool>(node.getProperty(name,value));};
    const auto number=[&](const char* name,float value,float low,float high){
        const float candidate=node.getProperty(name,value);
        return std::isfinite(candidate) ? std::clamp(candidate,low,high) : value;
    };
    const auto button=[&](const char* name,Button fallback){
        const auto value=token(name);
        if (value=="trigger") return Button::trigger;
        if (value=="grip") return Button::grip;
        if (value=="primary") return Button::primary;
        if (value=="menu") return Button::menu;
        return fallback;
    };
    if (token("presentation")=="both") output.presentation=Presentation::both;
    if (token("presentation")=="vr") output.presentation=Presentation::immersive;
    if (token("heading")=="world") output.heading=Heading::world;
    if (token("heading")=="controller") output.heading=Heading::controller;
    if (token("mirror")=="right") output.mirror=Mirror::right;
    if (token("mirror")=="off") output.mirror=Mirror::off;
    output.seated=boolean("seated",output.seated);
    output.continuous=boolean("continuous",output.continuous);
    output.roomScale=boolean("roomScale",output.roomScale);
    output.snap=boolean("snap",output.snap);
    output.teleportEnabled=boolean("teleport",output.teleportEnabled);
    output.haptics=boolean("haptics",output.haptics);
    output.replicateTracking=boolean("replicateTracking",output.replicateTracking);
    output.pointerVisible=boolean("pointerVisible",output.pointerVisible);
    output.height=number("height",output.height,0.75f,2.3f);
    output.speed=number("speed",output.speed,0,1);
    output.turnDegrees=number("turnDegrees",output.turnDegrees,10,90);
    output.turnRate=number("turnRate",output.turnRate,15,180);
    output.reach=number("reach",output.reach,0.5f,8);
    output.nearReach=number("nearReach",output.nearReach,0.15f,1);
    output.travel=number("travel",output.travel,1,12);
    output.interactionOffset=number("interactionOffset",output.interactionOffset,-0.25f,0.25f);
    output.select=button("select",output.select);
    output.grab=button("grab",output.grab);
    output.teleport=button("teleportButton",output.teleport);
    output.recenter=button("recenter",output.recenter);
    return output;
}
inline juce::ValueTree WriteSettings(const engine::vr::GameplaySettings& s)
{
    using namespace engine::vr;
    juce::ValueTree node("GameplayPresentation");
    const auto write=[&](const char* key,juce::var value){node.setProperty(key,std::move(value),nullptr);};
    const auto button=[](Button v) {
        switch (v) {
            case Button::trigger: return "trigger";
            case Button::grip: return "grip";
            case Button::primary: return "primary";
            case Button::menu: return "menu";
        }
        return "trigger";
    };
    write("presentation",juce::String(Description(s.presentation).data()));
    write("heading",s.heading==Heading::world ? "world" : s.heading==Heading::controller ? "controller" : "headset");
    write("mirror",s.mirror==Mirror::off ? "off" : s.mirror==Mirror::right ? "right" : "left");
    write("seated",s.seated); write("continuous",s.continuous); write("roomScale",s.roomScale);
    write("snap",s.snap); write("teleport",s.teleportEnabled); write("haptics",s.haptics);
    write("replicateTracking",s.replicateTracking); write("pointerVisible",s.pointerVisible);
    write("height",s.height); write("speed",s.speed); write("turnDegrees",s.turnDegrees); write("turnRate",s.turnRate);
    write("reach",s.reach); write("nearReach",s.nearReach); write("travel",s.travel); write("interactionOffset",s.interactionOffset);
    write("select",button(s.select)); write("grab",button(s.grab)); write("teleportButton",button(s.teleport));
    write("recenter",button(s.recenter));
    return node;
}
}
