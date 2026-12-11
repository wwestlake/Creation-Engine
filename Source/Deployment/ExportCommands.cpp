#include "ExportCommands.h"
#include "GameUi/GameUiSession.h"
#include "Assets/EngineAssetPack.h"
#include "Material/MaterialAssets.h"
#include "VR/GameplayVrDemo.h"
#include "Deployment/TerrainDemoGame.h"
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
// The fixture's terrain material: a Triplanar Sample over two texture assets of the project, into Surface Output. It gives the
// standalone verification a real material graph asset with real texture dependencies to export, load and report.
bool AddLabMaterial(const project::GameDocumentInfo& game,creation::assets::AssetCatalog& catalog,
                    std::map<String,juce::MemoryBlock>& binaries,String& error)
{
    const auto png=[](juce::Colour colour) {
        juce::Image image(juce::Image::ARGB,8,8,true);
        for (int y=0;y<8;++y) for (int x=0;x<8;++x) image.setPixelAt(x,y,colour);
        juce::MemoryOutputStream stream;
        juce::PNGImageFormat().writeImageToStream(image,stream);
        return juce::MemoryBlock(stream.getData(),stream.getDataSize());
    };
    juce::Array<creation::assets::AssetDependency> dependencies;
    std::string layers;
    for (const auto& [name,colour] : {std::pair<const char*,juce::Colour>{"lab-rock",juce::Colour(150,140,130)},
                                       std::pair<const char*,juce::Colour>{"lab-grass",juce::Colour(60,150,60)}}) {
        creation::assets::AssetDescriptor texture;
        texture.id=name; texture.versionId=String(name)+"-1"; texture.displayName=name;
        texture.kind=creation::assets::AssetKind::texture; texture.mediaType="image/png";
        texture.logicalPath=game.assetRoot()+"textures/"+name+".png";
        binaries[texture.logicalPath]=png(colour);
        catalog.assets.add(texture);
        dependencies.add({texture.id,texture.versionId});
        layers+=(layers.empty() ? "" : ";")+material::MakeAssetReference(texture.versionId.toStdString());
    }
    node_system::NodeTypeRegistry registry;
    material::RegisterMaterialNodes(registry);
    node_system::Graph graph("Material",node_system::GraphTarget::Material);
    auto* triplanar=node_system::AddRegisteredNode(graph,registry,"material.texture.triplanar");
    auto* surface=node_system::AddRegisteredNode(graph,registry,"material.surface.output");
    if (!triplanar || !surface) { error="The lab material nodes are not registered."; return false; }
    for (const auto& pin : triplanar->Inputs())
        if (pin.name=="layers") triplanar->FindPin(pin.id)->defaultValue=layers;
    for (const auto& pin : surface->Inputs())
        if (pin.name=="baseColor" && !graph.Connect(triplanar->Id(),triplanar->Outputs().front().id,surface->Id(),pin.id).has_value()) {
            error="The lab material could not be wired.";
            return false;
        }
    const String name="M_LabTerrain";
    creation::assets::AssetDescriptor descriptor;
    descriptor.id="lab-terrain-material"; descriptor.versionId="lab-terrain-material-1"; descriptor.displayName=name;
    descriptor.kind=creation::assets::AssetKind::material; descriptor.mediaType=material::mediaType;
    descriptor.logicalPath=material::MaterialLogicalPath(game.assetRoot(),name);
    descriptor.derivationKind=creation::assets::AssetDerivationKind::referential;
    descriptor.dependencies=dependencies;
    binaries[descriptor.logicalPath]=material::EncodeMaterialDocument(name,graph);
    catalog.assets.add(descriptor);
    return true;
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
    auto binaries=std::make_shared<std::map<String,juce::MemoryBlock>>();
    const auto demoFolder=Path(args,"--terrain-demo");
    if (demoFolder!=juce::File{}) {
        // The integrated terrain demonstration: what the editor authored and baked, with its material and its Pod.
        game.id="terrain-demo"; game.name="Cinder Ridge Terrain Demo";
        if (!AddTerrainDemo(demoFolder,game,*catalog,*blobs,*binaries,error)) return false;
        // A client plugin gives the valley its outdoors: a low evening sun, a sky and a light haze. Presentation only.
        (*blobs)[game.codeRoot()+"plugins/evening.plugin.json"]=
            R"({"name":"evening","version":"1.0.0","side":"client","module":"evening.frust","capabilities":["engine_client_env_set"]})";
        (*blobs)[game.codeRoot()+"plugins/evening.frust"]=
            R"frust(extern fn engine_client_env_set(key: String, value: f64) -> bool;
pub fn on_client_frame(tick: i64) -> i64 = {
    engine_client_env_set("enabled", 1.0);
    engine_client_env_set("time_of_day", 17.2);
    engine_client_env_set("fog_density", 0.004);
    1
}
)frust";
    } else {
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
    if (!AddLabMaterial(game,*catalog,*binaries,error)) return false;
    }
    assets::GameResources resources{
        std::move(catalog),
        [blobs,binaries](const auto& key,auto& data) {
            if (const auto binary=binaries->find(key); binary!=binaries->end()) { data=binary->second; return true; }
            const auto found=blobs->find(key);
            if (found==blobs->end()) return false;
            const auto& text=found->second;
            data=juce::MemoryBlock(text.toRawUTF8(),text.getNumBytesAsUTF8());
            return true;
        },
        [blobs,binaries] {
            juce::StringArray names;
            for (const auto& [key,value] : *blobs) { (void)value; names.add(key); }
            for (const auto& [key,value] : *binaries) { (void)value; names.add(key); }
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
    if (demoFolder!=juce::File{}) {
        // A streamed world (regions of 64 m, one cell out: the 128 m terrain is four regions, all in every player's view, so crossing a region boundary reloads nothing; the surface geometry is about 3 MB, under the 4 MiB single-view synchronization cap), straight into the game: no menu.
        selection.title="Cinder Ridge Terrain Demo"; selection.applicationId="com.lagdaemon.terrain-demo";
        selection.startup=""; selection.regionSize="64"; selection.streamRadius="1"; selection.world="terrain-demo";
    }
    const auto version=Option(args,"--version");
    if (version.isNotEmpty()) selection.version=version;
    return ExportGame({{},game,std::move(selection),output,Path(args,"--templates"),std::move(resources)},
        args.containsOption("--validate"),result,error,reporter);
}

std::unique_ptr<node_system::Graph> TriplanarGraph(const std::string& layers)
{
    node_system::NodeTypeRegistry registry;
    material::RegisterMaterialNodes(registry);
    auto graph=std::make_unique<node_system::Graph>("Material",node_system::GraphTarget::Material);
    auto* triplanar=node_system::AddRegisteredNode(*graph,registry,"material.texture.triplanar");
    auto* surface=node_system::AddRegisteredNode(*graph,registry,"material.surface.output");
    if (!triplanar || !surface) return nullptr;
    for (const auto& pin : triplanar->Inputs())
        if (pin.name=="layers") triplanar->FindPin(pin.id)->defaultValue=layers;
    for (const auto& pin : surface->Inputs())
        if (pin.name=="baseColor") graph->Connect(triplanar->Id(),triplanar->Outputs().front().id,surface->Id(),pin.id);
    return graph;
}

// Material graph persistence against a real project in the VFS: save texture assets and a material graph, refuse graphs with
// references that cannot resolve, close and reopen the project, and load the material back through the loader a packaged game
// uses. The textures here are ordinary assets saved with ProjectAssetService; the material is saved with SaveMaterialAsset.
bool VerifyMaterialAssets(juce::var& result,String& error)
{
    creation::suite::SuiteSettingsStore store;
    auto settings=store.load(error);
    if (error.isNotEmpty()) return false;
    creation::assets::ProjectSession project;
    if (!creation::assets::ProjectWorkspaceService::createProject(settings,creation::assets::SuiteAppDomain::engine,
            "material persistence "+juce::Uuid().toString().substring(0,8),"1.0","0.0.1",project,error)) return false;
    const auto id=project.getProjectId();
    const String root="Games/material-lab/";
    const auto fail=[&](const String& what) { error=what; return false; };
    const auto run=[&]() -> bool {
        const auto png=[](juce::Colour colour) {
            juce::Image image(juce::Image::ARGB,8,8,true);
            for (int y=0;y<8;++y) for (int x=0;x<8;++x) image.setPixelAt(x,y,colour);
            juce::MemoryOutputStream stream;
            juce::PNGImageFormat().writeImageToStream(image,stream);
            return juce::MemoryBlock(stream.getData(),stream.getDataSize());
        };
        creation::assets::AssetDescriptor rock,grass;
        for (const auto& [name,colour,out] : {std::tuple<const char*,juce::Colour,creation::assets::AssetDescriptor*>{"lab-rock",juce::Colour(150,140,130),&rock},
                                              std::tuple<const char*,juce::Colour,creation::assets::AssetDescriptor*>{"lab-grass",juce::Colour(60,150,60),&grass}}) {
            creation::assets::ProjectAssetService::ImportOptions options;
            options.kind=creation::assets::AssetKind::texture;
            options.displayName=name;
            options.logicalPath=root+"textures/"+name+".png";
            options.mediaType="image/png";
            if (!creation::assets::ProjectAssetService::saveGeneratedAsset(project,png(colour),options,*out,error)) return false;
        }
        if (!project.commit(error)) return false;
        const auto ref=[](const creation::assets::AssetDescriptor& a) { return material::MakeAssetReference((a.versionId.isEmpty() ? a.id : a.versionId).toStdString()); };

        node_system::NodeTypeRegistry registry;
        material::RegisterMaterialNodes(registry);
        const auto good=TriplanarGraph(ref(rock)+";"+ref(grass));
        if (!good) return fail("The test graph could not be built.");
        creation::assets::AssetDescriptor saved;
        if (!material::SaveMaterialAsset(project,root,"M_Terrain",*good,registry,saved,error)) return false;
        if (saved.dependencies.size()!=2) return fail("The saved material should list its two textures as dependencies.");

        const auto materialCount=[](const creation::assets::ProjectSession& s) {
            int count=0;
            for (const auto& d : s.getManifest().assetCatalog.query({creation::assets::AssetKind::material})) if (material::IsMaterialGraphAsset(d)) ++count;
            return count;
        };
        const auto before=materialCount(project);
        String refused;
        const auto filePath=TriplanarGraph("C:/textures/rock.png");
        if (material::SaveMaterialAsset(project,root,"M_FilePath",*filePath,registry,saved,refused) || !refused.contains("file path"))
            return fail("A graph with a file path should not save. Got: "+refused);
        const auto missing=TriplanarGraph("asset:no-such-texture");
        if (material::SaveMaterialAsset(project,root,"M_Missing",*missing,registry,saved,refused) || !refused.contains("No asset"))
            return fail("A graph with a missing asset should not save. Got: "+refused);
        if (materialCount(project)!=before || project.containsEntry(material::MaterialLogicalPath(root,"M_FilePath")))
            return fail("A refused material must leave the project unchanged.");

        // Close the project and open it again, as the editor does after a restart.
        creation::assets::ProjectSession reopened;
        if (!creation::assets::ProjectSession::open(settings,id,reopened,error)) return false;
        auto library=material::LoadMaterialLibrary(assets::ProjectResources(reopened));
        if (library.materials.size()!=1 || !library.materials[0].usable())
            return fail("The reopened project should hold one usable material. "+juce::JSON::toString(library.Describe()));
        if (library.materials[0].graphText!=node_system::SerializeGraph(*good)) return fail("The reopened graph differs from the saved one.");
        if (library.materials[0].references.size()!=2 || library.materials[0].references[0].asset->id!=rock.id || library.materials[0].references[1].asset->id!=grass.id)
            return fail("The reopened material does not resolve to the same textures.");
        juce::MemoryBlock image;
        std::string readError;
        if (!material::ReadTexture(assets::ProjectResources(reopened),library.materials[0].references[0],image,readError)) return fail(readError);
        if (!juce::ImageFileFormat::loadFrom(image.getData(),image.getSize()).isValid()) return fail("The texture's bytes do not decode as an image.");

        // Saving the same name again replaces it: one asset, the new graph.
        const auto single=TriplanarGraph(ref(rock));
        if (!material::SaveMaterialAsset(reopened,root,"M_Terrain",*single,registry,saved,error)) return false;
        creation::assets::ProjectSession again;
        if (!creation::assets::ProjectSession::open(settings,id,again,error)) return false;
        library=material::LoadMaterialLibrary(assets::ProjectResources(again));
        if (materialCount(again)!=1 || library.materials.size()!=1 || library.materials[0].references.size()!=1 || saved.dependencies.size()!=1)
            return fail("Saving a material again should replace it. "+juce::JSON::toString(library.Describe()));

        auto* object=new juce::DynamicObject();
        object->setProperty("materials",static_cast<int>(library.materials.size()));
        object->setProperty("textures",2);
        object->setProperty("refusedFilePath",refused.isNotEmpty());
        result=juce::var(object);
        return true;
    };
    const bool success=run();
    String cleanup;
    if (!creation::assets::ProjectContainerService::deleteProject(settings,id,cleanup)) {
        error+=(error.isEmpty() ? "" : "\n")+String("Could not remove the generated verification project: ")+cleanup;
        return false;
    }
    return success;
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

// Read-only: loads the selected project's material library exactly as the editor, Player and Server do, and reports each
// material, whether it is usable and what its texture references resolve to. Used to check assets other apps published.
static bool DescribeMaterials(const juce::ArgumentList& args,juce::var& result,String& error)
{
    const auto id=Option(args,"--project");
    if (id.isEmpty()) { error="Select a Suite project with --project."; return false; }
    creation::suite::SuiteSettingsStore store;
    const auto settings=store.load(error);
    creation::assets::ProjectSession session;
    if (error.isNotEmpty() || !creation::assets::ProjectSession::open(settings,id,session,error)) return false;
    const auto resources=assets::ProjectResources(session);
    const auto library=material::LoadMaterialLibrary(resources);
    result=library.Describe();
    juce::Array<juce::var> list;
    for (const auto& m : library.materials) {
        auto* entry=new juce::DynamicObject();
        entry->setProperty("name",m.name);
        entry->setProperty("asset",m.asset.id);
        entry->setProperty("path",m.asset.logicalPath);
        entry->setProperty("usable",m.usable());
        juce::Array<juce::var> refs;
        for (const auto& r : m.references) {
            auto* ref=new juce::DynamicObject();
            ref->setProperty("reference",juce::String(r.reference));
            ref->setProperty("ok",r.ok());
            if (r.asset) ref->setProperty("asset",r.asset->id);
            if (!r.problem.empty()) ref->setProperty("problem",juce::String(r.problem));
            if (!r.runtime.empty()) ref->setProperty("runtime",juce::String(r.runtime));
            if (r.ok() && r.asset) {
                juce::MemoryBlock bytes;
                std::string readError;
                const bool read=material::ReadTexture(resources,r,bytes,readError);
                ref->setProperty("decodes",read && juce::ImageFileFormat::loadFrom(bytes.getData(),bytes.getSize()).isValid());
            }
            refs.add(juce::var(ref));
        }
        entry->setProperty("references",refs);
        list.add(juce::var(entry));
    }
    result.getDynamicObject()->setProperty("list",list);
    return true;
}

bool IsExportCommand(const juce::ArgumentList& args)
{
    return args.containsOption("--export-game") || args.containsOption("--verify-standalone-export") || args.containsOption("--verify-material-assets") || args.containsOption("--describe-materials");
}
int RunExportCommand(const juce::ArgumentList& args)
{
    juce::var result;
    String error;
    bool ok=false;
    if (args.containsOption("--describe-materials")) {
        ok=DescribeMaterials(args,result,error);
    } else if (args.containsOption("--verify-material-assets")) {
        if (juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_EXPORT_FIXTURE",{})=="1") ok=VerifyMaterialAssets(result,error);
        else error="The material verification fixture is disabled.";
    } else if (args.containsOption("--verify-standalone-export")) {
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
