#pragma once

#include "GameUiDesktop.h"
#include "Assets/GameResources.h"
#include <creation/assets/ProjectSession.h>
#include <creation/frust/PluginRuntime.h>

#include "Project/EngineGameDocument.h"

namespace ce { class ViewportComponent; }
namespace ce::gameui
{
class ProjectUi final {
public:
    ProjectUi(creation::assets::ProjectSession session,project::GameDocumentInfo game);
    ProjectUi(assets::GameResources resources,project::GameDocumentInfo game);
    bool load(Definition& document,String& error) const;
    bool loadAt(const String& path,Definition& document,String& error) const;
    bool save(const Definition& document,String& error);
    bool resolve(const String& reference,juce::MemoryBlock& data) const;
    juce::StringArray resources() const;
    bool installDemo(Definition& document,String& error,bool immersive=false);
private:
    creation::assets::ProjectSession project_;
    project::GameDocumentInfo game_;
    assets::GameResources resources_;
};
Definition demonstration(bool immersive=false);
String demonstrationScript(bool immersive=false);

class Session final {
public:
    Session();
    ~Session();
    Surface& surface() { return surface_; }
    Runtime& runtime() { return runtime_; }
    void attach(ViewportComponent& viewport,engine::World& world);
    bool open(Definition definition,Resources::Read provider,bool demo,String& error);
    void clear();
    void update();
    var inspect() const;
    bool inject(const var& command);
    void setVrBridge(std::function<var(const String&,const var&)> bridge) { vrBridge_=std::move(bridge); }
    using ApplicationBridge=std::function<var(const String&,const var&)>;
    void setApplicationBridge(ApplicationBridge bridge) { applicationBridge_=std::move(bridge); }
    void notifyApplication(const char* handler) { call(handler); }
    void notifyVr(const char* handler) { call(handler); }
    // Receives events whose handler name starts with "engine." (Engine-supplied canvases), instead of FRust.
    using SystemHandler=std::function<void(const String&,const Event&)>;
    void setSystemHandler(SystemHandler handler) { systemHandler_=std::move(handler); }
private:
    bool compile(const String& name,const String& source,String& error);
    void call(const String& handler);
    var command(const String& operation,const var& arguments);
    static const char* hostCall(const char* operation,const char* json);
    static const char* hostEvent();
    static const char* hostVr(const char* operation,const char* json);
    std::function<var(const String&,const var&)> vrBridge_;
    ApplicationBridge applicationBridge_;
    SystemHandler systemHandler_;
    static const char* returnString(String value);

    Runtime runtime_;
    Resources resources_;
    Surface surface_{runtime_,resources_};
    Resources::Read provider_;
    creation::frust::PluginRuntime script_{"creation-engine"};
    ViewportComponent* viewport_{};
    String error_;
    std::int64_t calls_{};
};
}
