#include "ExportCommands.h"
#include "GameUi/GameUiSession.h"
#include "Assets/EngineAssetPack.h"
#include "VR/GameplayVrDemo.h"
#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/assets/ProjectContainerService.h>
#include <creation/suite/SuiteSettings.h>
#include <array>
#include <iostream>
#include <map>
#include <tuple>

namespace ce::deployment
{
namespace
{
using juce::String;
juce::File Path(const juce::ArgumentList& args,const char* key)
{
    const auto path=Option(args,key);
    return path.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(path);
}
void Deliver(const juce::ArgumentList& args,const juce::var& result)
{
    const auto json=juce::JSON::toString(result,false);
    const auto path=Path(args,"--result");
    if (path!=juce::File{}) path.replaceWithText(json);
    std::cout << json << std::endl;
}

bool SelectedGame(const juce::ArgumentList& args,creation::assets::ProjectSession& session,
                  project::GameDocumentInfo& game,String& error)
{
    const auto id=Option(args,"--project");
    if (id.isEmpty()) { error="Select a Suite project with --project."; return false; }
    creation::suite::SuiteSettingsStore store;
    const auto settings=store.load(error);
    if (error.isNotEmpty() || !creation::assets::ProjectWorkspaceService::openProject(settings,id,session,error)) return false;
    juce::Array<project::GameDocumentInfo> games;
    if (!project::EngineGameDocumentStore::loadGames(session,games,error)) return false;
    const auto selection=Option(args,"--game");
    for (const auto& candidate : games) {
        if (candidate.id==selection || candidate.name.equalsIgnoreCase(selection) || (selection.isEmpty() && games.size()==1)) {
            game=candidate;
            return true;
        }
    }
    error="Select an authored game with --game ID or name.";
    return false;
}

bool MakeMenu(String& definition,String& source,String& error)
{
    using namespace gameui;
    Definition ui;
    ui.script="ui/startup.frust";
    Interface menu;
    menu.id="main-menu"; menu.extent={800,450};
    auto title=defaultProperties("label");
    put(title,"text","Djehuti Deployment Lab"); put(title,"fontSize",34);
    put(title,"x",140); put(title,"y",91); put(title,"width",545); put(title,"height",54);
    menu.nodes.push_back({"title",{},"label",{},title,{},{}});
    for (const auto& [id,label,handler,top] : std::array<std::tuple<const char*,const char*,const char*,int>,3>{{
        {"play","Open local world","play_local",168},{"vr","Open local world in VR","play_vr",227},{"exit","Exit","exit_game",286}}}) {
        auto control=defaultProperties("button"); auto events=object();
        put(control,"text",label); put(control,"x",147); put(control,"y",top);
        put(control,"width",310); put(control,"height",46); put(events,"activate",handler);
        menu.nodes.push_back({id,{},"button",{},control,events,{}});
    }
    ui.interfaces.push_back(std::move(menu));
    if (!validate(ui,error)) return false;
    constexpr auto script=R"frust(manifest "{\"name\":\"deployment-menu\",\"version\":\"1.0.0\",\"intendedApplications\":[\"creation-engine\"]}";
extern fn engine_ui_call(operation: String, args: String) -> String;
pub fn on_app_start(frame: i64) -> i64 = {
    engine_ui_call("app.inspect", "{}");
    frame
}
pub fn play_local(frame: i64) -> i64 = {
    engine_ui_call("app.start-local", "{}");
    frame
}
pub fn play_vr(frame: i64) -> i64 = {
    engine_ui_call("app.start-local", "{\"vr\":true}");
    frame
}
pub fn exit_game(frame: i64) -> i64 = {
    engine_ui_call("app.quit", "{}");
    frame
}
)frust";
    definition=encode(ui);
    source=script;
    return true;
}
bool ClickableMenu(creation::assets::ProjectSession& session,const project::GameDocumentInfo& game,String& error)
{
    String definition,source;
    if (!MakeMenu(definition,source,error)) return false;
    const auto write=[&](const String& path,const String& text) {
        return session.writeEntry(game.assetRoot()+path,juce::MemoryBlock(text.toRawUTF8(),text.getNumBytesAsUTF8()));
    };
    if (write("ui/startup.json",definition) && write("ui/startup.frust",source)) return true;
    error=session.getLastWriteError();
    return false;
}
std::vector<Profile> DemoProfiles(const project::GameDocumentInfo& game)
{
    auto debug=DefaultProfile(game);
    debug.id="verify-combined"; debug.applicationId="com.lagdaemon.deployment-lab"; debug.target="combined";
    debug.title="Djehuti Deployment Lab"; debug.publisher="LagDaemon Software";
    debug.configuration="Debug"; debug.startup="ui/startup.json"; debug.diagnostics=true;
    debug.regionSize="4"; debug.archive=true;
    auto release=debug;
    release.id="release-combined"; release.configuration="Release"; release.diagnostics=false;
    return {debug,release};
}
const Profile* SelectProfile(const std::vector<Profile>& profiles,const String& name)
{
    for (const auto& candidate : profiles)
        if (name.isEmpty() || name==candidate.id) return &candidate;
    return nullptr;
}
bool VerifyIsolated(const juce::ArgumentList& args,const juce::File& output,juce::var& result,String& error)
{
    const auto reporter=[](const auto& step){std::cerr << step << std::endl;};
    const auto pack=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("EnginePack");
    project::GameDocumentInfo game;
    game.id="deployment-lab"; game.name="OpenXR Gameplay Lab"; game.entrySceneId="entry";
    game.scenes.add({"entry","Lab",{}});
    game.playerSlots.add({"player-1","Player A",{}, {}, {}, {}});
    game.playerSlots.add({"player-2","Player B",{}, {}, {}, {}});
    game.requiredPacks.add({assets::EngineAssetPack::packId,assets::EngineAssetPack::version});
    game.inputMappingPackId=assets::EngineAssetPack::packId;
    game.inputMappingPackVersion=assets::EngineAssetPack::version;
    game.inputMappingEntryPath=assets::EngineAssetPack::defaultInputMappingPath();
    game.vr.presentation=engine::vr::Presentation::both;
    game.vr.replicateTracking=true;
    auto blobs=std::make_shared<std::map<String,String>>();
    auto catalog=std::make_shared<creation::assets::AssetCatalog>();
    String mainUi,mainUiSource;
    if (!MakeMenu(mainUi,mainUiSource,error)) return false;
    (*blobs)[game.scenePath("entry")]=vr::GameplayLabScene();
    (*blobs)[game.assetRoot()+"ui/startup.json"]=mainUi;
    (*blobs)[game.assetRoot()+"ui/startup.frust"]=mainUiSource;
    (*blobs)[game.assetRoot()+"ui/interfaces.json"]=gameui::encode(gameui::demonstration(true));
    (*blobs)[game.assetRoot()+"ui/vr-demo.frust"]=gameui::demonstrationScript(true);
    auto behavior=Object();
    Put(behavior,"kind","behavior"); Put(behavior,"authoringMode","source"); Put(behavior,"content",vr::GameplayLabBehavior());
    creation::assets::AssetDescriptor pod;
    pod.id="openxr-gameplay-demo"; pod.versionId="openxr-gameplay-demo-1";
    pod.displayName=pod.id; pod.kind=creation::assets::AssetKind::pod;
    pod.logicalPath="engine/pods/openxr-gameplay-demo.json";
    (*blobs)[pod.logicalPath]=juce::JSON::toString(behavior,true);
    catalog->assets.add(pod);
    assets::GameResources resources{
        std::move(catalog),
        [blobs](const auto& key,auto& data) {
            const auto found=blobs->find(key);
            if (found==blobs->end()) return false;
            const auto& text=found->second;
            data=juce::MemoryBlock(text.toRawUTF8(),text.getNumBytesAsUTF8());
            return true;
        },
        [blobs] {
            juce::StringArray names;
            for (const auto& [key,value] : *blobs) { (void)value; names.add(key); }
            return names;
        },
        [pack](const auto& id,const auto& version,const auto& key,auto& data) {
            return id==assets::EngineAssetPack::packId && version==assets::EngineAssetPack::version &&
                PortablePath(key) && pack.getChildFile(key).loadFileAsData(data);
        },
        [pack](const auto& id,const auto& version) {
            juce::StringArray names;
            if (id==assets::EngineAssetPack::packId && version==assets::EngineAssetPack::version)
                for (const auto& file : pack.findChildFiles(juce::File::findFiles,true))
                    names.add(file.getRelativePathFrom(pack).replaceCharacter('\\','/'));
            return names;
        }
    };
    const auto profiles=DemoProfiles(game);
    const auto* selected=SelectProfile(profiles,Option(args,"--profile"));
    if (!selected) { error="Unknown demonstration export profile."; return false; }
    auto selection=*selected;
    const auto version=Option(args,"--version");
    if (version.isNotEmpty()) selection.version=version;
    return ExportGame({{},game,std::move(selection),output,Path(args,"--templates"),std::move(resources)},
        args.containsOption("--validate"),result,error,reporter);
}

bool VerifyExport(const juce::ArgumentList& args,juce::var& result,String& error)
{
    const auto output=Path(args,"--output");
    if (!args.containsOption("--validate") && (output==juce::File{} || output.exists())) {
        error="Use a fresh --output for the verification lab.";
        return false;
    }
    if (args.containsOption("--isolated-fixture")) return VerifyIsolated(args,output,result,error);
    creation::suite::SuiteSettingsStore store;
    auto settings=store.load(error);
    if (error.isNotEmpty()) return false;
    creation::assets::ProjectSession project;
    if (!creation::assets::ProjectWorkspaceService::createProject(settings,creation::assets::SuiteAppDomain::engine,
            "ENG-011 verification "+juce::Uuid().toString().substring(0,8),"1.0","0.0.1",project,error)) return false;
    const auto id=project.getProjectId();
    project::GameDocumentInfo game;
    project::SceneDocumentInfo scene;
    bool success=InstallExportDemo(project,game,scene,error);
    if (success) {
        std::vector<Profile> profiles;
        success=LoadProfiles(project,game,profiles,error) && profiles.size()==2;
        if (success) {
            const auto* profile=SelectProfile(profiles,Option(args,"--profile"));
            if (!profile) { error="Unknown demonstration export profile."; success=false; }
            else success=ExportGame({project,game,*profile,output,Path(args,"--templates")},false,result,error,
                [](const auto& stage){std::cerr << stage << std::endl;});
        }
    }
    String cleanup;
    if (!creation::assets::ProjectContainerService::deleteProject(settings,id,cleanup)) {
        error+=(error.isEmpty() ? "" : "\n")+String("Could not remove the generated verification project: ")+cleanup;
        return false;
    }
    return success;
}
}

bool InstallExportDemo(creation::assets::ProjectSession& session,project::GameDocumentInfo& game,
                       project::SceneDocumentInfo& scene,juce::String& error)
{
    if (!vr::InstallDemo(session,game,scene,error) || !ClickableMenu(session,game,error)) return false;
    return SaveProfiles(session,game,DemoProfiles(game),error) && session.commit(error);
}

bool IsExportCommand(const juce::ArgumentList& args)
{
    return args.containsOption("--export-game") || args.containsOption("--verify-standalone-export");
}
int RunExportCommand(const juce::ArgumentList& args)
{
    juce::var result;
    String error;
    bool ok=false;
    if (args.containsOption("--verify-standalone-export")) {
        if (juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_EXPORT_FIXTURE",{})=="1")
            ok=VerifyExport(args,result,error);
        else error="The export verification fixture is disabled.";
    } else {
        ExportRequest request;
        if (SelectedGame(args,request.project,request.game,error)) {
            const auto profileFile=Path(args,"--profile-file");
            const auto selection=Option(args,"--profile");
            if (profileFile!=juce::File{}) {
                if (!profileFile.existsAsFile() || profileFile.getSize()>1024*1024)
                    error="The requested profile file is missing or too large.";
                else ok=FromJson(juce::JSON::parse(profileFile.loadFileAsString()),request.profile,error);
            } else {
                std::vector<Profile> profiles;
                if (LoadProfiles(request.project,request.game,profiles,error)) {
                    for (const auto& p : profiles) if (p.id==selection) { request.profile=p; ok=true; break; }
                    if (!ok) error="The requested saved export profile was not found.";
                }
            }
            if (ok) {
                const auto version=Option(args,"--version");
                if (version.isNotEmpty()) request.profile.version=version;
                request.output=Path(args,"--output");
                request.templateRoot=Path(args,"--templates");
                ok=ExportGame(request,args.containsOption("--validate"),result,error,[](const auto& step) {
                    std::cerr << step << std::endl;
                });
            }
        }
    }
    if (!result.isObject()) result=Object();
    Put(result,"ok",ok);
    if (!ok) Put(result,"error",error.isEmpty() ? "The export failed." : error);
    Deliver(args,result);
    return ok ? 0 : 2;
}
}
