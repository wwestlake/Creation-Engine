#pragma once

#include "GameUiDesktop.h"
#include "GameUi/Localization.h"
#include "Assets/GameResources.h"
#include <creation/assets/ProjectSession.h>
#include <creation/frust/PluginRuntime.h>

#include "Project/EngineGameDocument.h"
#include <map>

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
    // The game's string table (localization/strings.json, docs/LOCALIZATION.md). A game without one gets an empty table.
    bool loadStrings(localization::StringTable& table,String& error) const;
    bool saveStrings(const localization::StringTable& table,String& error);
    juce::StringArray resources() const;
    bool installDemo(Definition& document,String& error,bool immersive=false);
private:
    creation::assets::ProjectSession project_;
    project::GameDocumentInfo game_;
    assets::GameResources resources_;
};
Definition demonstration(bool immersive=false);
String demonstrationScript(bool immersive=false);
// Developer fixture (DJEHUTI_DEV_STRINGS_FIXTURE=1 with the UI fixture, docs/LOCALIZATION.md): the demonstration's menu with its
// texts as @keys and English / Deutsch buttons, and the string table for them.
void localizeDemonstration(Definition& definition);
localization::StringTable demonstrationStrings();

class Session final {
public:
    Session();
    ~Session();
    Surface& surface() { return surface_; }
    Runtime& runtime() { return runtime_; }
    void attach(ViewportComponent& viewport,engine::World& world);
    bool open(Definition definition,Resources::Read provider,bool demo,String& error);
    void clear();
    // The game's interface package could not be read or was rejected: the client shows no game interfaces, and
    // ui.inspect / game.client.inspect report the reason as packageError (kept until the next successful open).
    void setPackageError(const String& error) { packageError_=error; }
    void update();
    var inspect() const;
    var inspectSummary() const;
    bool inject(const var& command);
    void setVrBridge(std::function<var(const String&,const var&)> bridge) { vrBridge_=std::move(bridge); }
    using ApplicationBridge=std::function<var(const String&,const var&)>;
    void setApplicationBridge(ApplicationBridge bridge) { applicationBridge_=std::move(bridge); }
    void notifyApplication(const char* handler) { call(handler); }
    void notifyVr(const char* handler) { call(handler); }
    // Receives events whose handler name starts with `prefix` (an Engine-supplied canvas: "engine.system.",
    // "engine.inventory."), instead of FRust. One handler per prefix; setting it again replaces it.
    using SystemHandler=std::function<void(const String&,const Event&)>;
    void setSystemHandler(const String& prefix,SystemHandler handler) { systemHandlers_[prefix]=std::move(handler); }
    // The language this game's interfaces show (docs/LOCALIZATION.md). Kept across open/clear.
    localization::Localizer& localizer() { return localizer_; }
    const localization::Localizer& localizer() const { return localizer_; }
    // Loads the game's string table and logs a broken one; the language the player chose stays if the table has it.
    void useStrings(const ProjectUi& project);
private:
    bool compile(const String& name,const String& source,String& error);
    void call(const String& handler);
    var command(const String& operation,const var& arguments);
    void publishApplicationResult(const String& prefix,const var& value,int depth);
    static const char* hostCall(const char* operation,const char* json);
    static const char* hostEvent();
    static const char* hostVr(const char* operation,const char* json);
    std::function<var(const String&,const var&)> vrBridge_;
    ApplicationBridge applicationBridge_;
    juce::uint32 lastTick_=0;
    std::map<String,SystemHandler> systemHandlers_;
    static const char* returnString(String value);

    Runtime runtime_;
    localization::Localizer localizer_;
    Resources resources_;
    Surface surface_{runtime_,resources_};
    Resources::Read provider_;
    creation::frust::PluginRuntime script_{"creation-engine"};
    ViewportComponent* viewport_{};
    String error_;
    String packageError_;
    std::int64_t calls_{};
};
}
