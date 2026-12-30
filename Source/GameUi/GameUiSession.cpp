#include "GameUiSession.h"

#include "Assets/AssetPackStore.h"
#include "Render/ViewportComponent.h"
#include "Scene/TransformHierarchy.h"

#include <algorithm>
#include <deque>

namespace ce::gameui
{
namespace
{
thread_local Session* current{};
thread_local std::deque<std::string> returned;

struct ScriptScope {
    explicit ScriptScope(Session* owner) : previous(std::exchange(current,owner)) { if (!previous) returned.clear(); }
    ~ScriptScope() { current=previous; if (!previous) returned.clear(); }
    Session* previous;
};
constexpr auto scriptSlot="game-ui";
constexpr auto documentEntry="ui/interfaces.json";

// An application call (app.connect, app.server.launch, ...) may name form fields: a text value "$state.<key>" is replaced by that
// UI state value (a text input bound to it, or a number), the way a request's arguments are. Objects and arrays are walked.
// A named field that is missing or empty makes the whole call fail rather than send a blank. Scripts cannot join text themselves.
var resolveStateTokens(const Runtime& runtime,const var& value,bool& ok,int depth)
{
    if (depth>6) { ok=false; return {}; }
    if (value.isString()) {
        const auto token=value.toString();
        // "$state?.name" is a field that may be left empty; "$state.name" must have something in it.
        if (token.startsWith("$state?.")) {
            const auto optional=runtime.value(token.substring(8));
            return optional.isVoid() ? var(String()) : optional;
        }
        if (!token.startsWith("$state.")) return value;
        const auto found=runtime.value(token.substring(7));
        if (found.isVoid() || (found.isString() && found.toString().isEmpty())) { ok=false; return {}; }
        return found;
    }
    if (const auto* list=value.getArray()) {
        juce::Array<var> resolved;
        for (const auto& item : *list) resolved.add(resolveStateTokens(runtime,item,ok,depth+1));
        return var(resolved);
    }
    if (const auto* object=value.getDynamicObject()) {
        auto* copy=new juce::DynamicObject();
        for (const auto& property : object->getProperties())
            copy->setProperty(property.name,resolveStateTokens(runtime,property.value,ok,depth+1));
        return var(copy);
    }
    return value;
}

Vec3 cast(juce::Vector3D<float> v) { return {v.x,v.y,v.z}; }
Plane transform(const juce::Matrix3D<float>& m,const Plane& p)
{
    const auto multiply=[&](Vec3 v,bool position) {
        const auto* data=m.mat;
        return Vec3{data[0]*v.x+data[4]*v.y+data[8]*v.z+(position ? data[12] : 0),
                    data[1]*v.x+data[5]*v.y+data[9]*v.z+(position ? data[13] : 0),
                    data[2]*v.x+data[6]*v.y+data[10]*v.z+(position ? data[14] : 0)};
    };
    return {multiply(p.origin,true),multiply(p.across,false),multiply(p.down,false)};
}
var failure(const String& message)
{
    auto result=object();
    put(result,"ok",false); put(result,"error",message);
    return result;
}
var answer(var value)
{
    auto result=object();
    put(result,"ok",true); put(result,"value",std::move(value));
    return result;
}
}
ProjectUi::ProjectUi(creation::assets::ProjectSession session,project::GameDocumentInfo game)
    : project_(std::move(session)),game_(std::move(game)),resources_(assets::ProjectResources(project_)) {}
ProjectUi::ProjectUi(assets::GameResources resources,project::GameDocumentInfo game)
    : game_(std::move(game)),resources_(std::move(resources)) {}

bool ProjectUi::loadAt(const String& path,Definition& document,String& error) const
{
    juce::MemoryBlock bytes;
    if (!resources_ || !resources_.read(game_.assetRoot()+path,bytes)) {
        error="Could not read interface "+path+".";
        return false;
    }
    return decode(bytes.toString(),document,error);
}

bool ProjectUi::load(Definition& document,String& error) const
{
    if (!project_.isValid()) {
        if (resources_ && resources_.entries && resources_.entries().contains(game_.assetRoot()+documentEntry))
            return loadAt(documentEntry,document,error);
        document={};
        return true;
    }
    juce::MemoryBlock bytes;
    bool found=false;
    if (!project_.readOptionalEntry(game_.assetRoot()+documentEntry,bytes,found,error)) return false;
    if (!found) { document={}; return true; }
    return decode(bytes.toString(),document,error);
}
bool ProjectUi::loadStrings(localization::StringTable& table,String& error) const
{
    table={};
    const auto path=game_.assetRoot()+localization::StringTable::entryPath;
    juce::MemoryBlock bytes;
    if (project_.isValid()) {
        bool found=false;
        if (!project_.readOptionalEntry(path,bytes,found,error)) return false;
        if (!found) return true;
    } else {
        if (!resources_ || !resources_.entries || !resources_.entries().contains(path)) return true;
        if (!resources_.read(path,bytes)) { error="Could not read the string table."; return false; }
    }
    if (bytes.getSize()>16*1024*1024) { error="The string table exceeds 16 MB."; return false; }
    return table.Parse(bytes.toString(),error);
}
bool ProjectUi::saveStrings(const localization::StringTable& table,String& error)
{
    if (!project_.isValid() || game_.id.isEmpty()) { error="Open a game project before saving."; return false; }
    const auto json=table.ToJson();
    if (!project_.writeEntry(game_.assetRoot()+localization::StringTable::entryPath,juce::MemoryBlock(json.toRawUTF8(),json.getNumBytesAsUTF8()))) {
        error=project_.getLastWriteError();
        return false;
    }
    return true;
}
bool ProjectUi::save(const Definition& document,String& error)
{
    if (!project_.isValid() || game_.id.isEmpty()) { error="Open a game project before saving."; return false; }
    if (!validate(document,error)) return false;
    const auto json=encode(document);
    if (json.getNumBytesAsUTF8()>2*1024*1024) { error="The interface document exceeds the storage limit."; return false; }
    if (!project_.writeEntry(game_.assetRoot()+documentEntry,juce::MemoryBlock(json.toRawUTF8(),json.getNumBytesAsUTF8()))) {
        error=project_.getLastWriteError();
        return false;
    }
    return true;
}
bool ProjectUi::resolve(const String& reference,juce::MemoryBlock& data) const
{
    if (!resources_ || reference.isEmpty() || !assetReference(reference)) return false;
    if (reference.startsWith(assets::assetReferencePrefix)) {
        const auto* asset=assets::FindReferencedAsset(resources_.catalog.get(),reference);
        return asset && resources_.read(asset->logicalPath,data);
    }
    if (reference.startsWith("pack/")) {
        const auto identifier=reference.fromFirstOccurrenceOf("/",false,false);
        const auto id=identifier.upToFirstOccurrenceOf("/",false,false);
        const auto versionAndPath=identifier.fromFirstOccurrenceOf("/",false,false);
        const auto version=versionAndPath.upToFirstOccurrenceOf("/",false,false);
        const auto entry=versionAndPath.fromFirstOccurrenceOf("/",false,false);
        const bool pinned=std::any_of(game_.requiredPacks.begin(),game_.requiredPacks.end(),
            [&](const auto& pack){return pack.packId==id && pack.version==version;});
        return pinned && entry.isNotEmpty() && resources_.pack && resources_.pack(id,version,entry,data);
    }
    return resources_.read(game_.assetRoot()+reference,data);
}
juce::StringArray ProjectUi::resources() const
{
    juce::StringArray entries;
    const auto root=game_.assetRoot();
    for (const auto& path : project_.listEntryPaths())
        if (path.startsWith(root)) entries.add(path.substring(root.length()));
    for (const auto& asset : project_.getManifest().assetCatalog.assets) {
        if (asset.logicalPath.endsWithIgnoreCase(".png") || asset.logicalPath.endsWithIgnoreCase(".jpg")
            || asset.logicalPath.endsWithIgnoreCase(".ttf") || asset.logicalPath.endsWithIgnoreCase(".otf"))
            entries.add(assets::AssetReferenceFor(asset.versionId));
    }
    entries.removeDuplicates(false);
    entries.sort(true);
    return entries;
}
bool ProjectUi::installDemo(Definition& document,String& error,bool immersive)
{
    if (!project_.isValid()) { error="Open a game project before installing the demonstration."; return false; }
    document=demonstration(immersive);
    const auto script=demonstrationScript(immersive);
    const auto scriptPath=game_.assetRoot()+document.script;
    if (!project_.containsEntry(scriptPath)
        && !project_.writeEntry(scriptPath,
            juce::MemoryBlock(script.toRawUTF8(),script.getNumBytesAsUTF8()))) {
        error=project_.getLastWriteError(); return false;
    }
    return true;
}

void Session::useStrings(const ProjectUi& project)
{
    localization::StringTable table;
    String error;
    if (!project.loadStrings(table,error)) juce::Logger::writeToLog("Game UI string table: "+error);
    localizer_.SetTable(std::move(table));
}
Session::Session()
{
    resources_.setLocalizer(&localizer_);
    script_.registerHostFunction("engine_ui_call",reinterpret_cast<void*>(&Session::hostCall));
    script_.registerHostFunction("engine_vr_call",reinterpret_cast<void*>(&Session::hostVr));
    script_.registerHostFunction("engine_ui_event",reinterpret_cast<void*>(&Session::hostEvent));
    runtime_.setHandler([this](const auto& name,const auto& event) {
        // "engine.*" handlers belong to Engine-supplied canvases (the VR system menu); FRust names cannot contain dots.
        // A language menu needs no script: a control whose handler is "engine.language.<code>" switches to that language.
        if (name.startsWith("engine.language.")) { localizer_.SetLanguage(name.fromFirstOccurrenceOf("engine.language.",false,false)); return; }
        if (name.startsWith("engine.")) {
            for (const auto& [prefix,handler] : systemHandlers_)
                if (name.startsWith(prefix) && handler) { handler(name,event); break; }
            return;
        }
        call(name);
    });
}
Session::~Session() { script_.unloadAll(); }
void Session::attach(ViewportComponent& viewport,engine::World& world)
{
    viewport_=&viewport;
    surface_.setWorldProjection([&viewport](Point point)->std::optional<Ray>{
        juce::Vector3D<float> from,dir;
        if (!viewport.GameUiRay({static_cast<float>(point.x),static_cast<float>(point.y)},from,dir)) return {};
        return Ray{cast(from),cast(dir)};
    },[&world](const String& identity,const Plane& base)->std::optional<Plane>{
        std::lock_guard lock(world.RegistryMutex());
        const auto& registry=world.Registry();
        const auto view=registry.view<const scene::InstanceId>();
        for (const auto entity : view)
            if (view.get<const scene::InstanceId>(entity).value==identity)
                return transform(scene::WorldModelMatrix(registry,entity),base);
        // A replaceable scene assembly can expose a unique, authored anchor name.
        entt::entity named=entt::null;
        for (const auto [entity,name] : registry.view<const scene::Name>().each()) {
            if (name.value!=identity) continue;
            if (named!=entt::null) return {};
            named=entity;
        }
        return named==entt::null ? std::nullopt
            : std::optional<Plane>{transform(scene::WorldModelMatrix(registry,named),base)};
    });
}
bool Session::compile(const String& name,const String& source,String& error)
{
    ::frust::CompileRequest request;
    request.sources.push_back({name.toStdString(),source.toStdString()});
    const auto path=name.upToLastOccurrenceOf("/",true,false);
    request.siblingFiles=[&,path](const std::string& module,std::string& contents) {
        const String reference=path+String(module);
        juce::MemoryBlock bytes;
        if (!assetReference(reference) || !provider_ || !provider_(reference,bytes) || bytes.getSize()>512*1024) return false;
        contents=bytes.toString().toStdString();
        return true;
    };
    std::string message;
    const ScriptScope scope(this);
    if (!script_.loadSource(scriptSlot,request,message)) { error=String(message); return false; }
    return true;
}
bool Session::open(Definition definition,Resources::Read provider,bool demo,String& error)
{
    clear();
    packageError_.clear();
    provider_=std::move(provider);
    resources_.setProvider(provider_);
    const auto entry=definition.script;
    if (!runtime_.load(std::move(definition),error)) { error_=packageError_=error; return false; }
    if (entry.isNotEmpty()) {
        juce::MemoryBlock bytes;
        String content;
        if (demo && (entry=="ui/demo.frust" || entry=="ui/vr-demo.frust"))
            content=demonstrationScript(entry=="ui/vr-demo.frust");
        else if (provider_ && provider_(entry,bytes) && bytes.getSize()<=512*1024) content=bytes.toString();
        if (content.isEmpty() || !compile(entry,content,error)) {
            if (error.isEmpty()) error="The interface FRust source could not be loaded.";
            error_=error;
            return false;
        }
    }
    const auto validateHandlers=[this](const std::vector<Node>& nodes) {
        for (const auto& node : nodes)
            if (const auto* events=node.events.getDynamicObject())
                for (const auto& event : events->getProperties())
                    if (const auto handler=event.value.toString();
                        !handler.startsWith("engine.") && !script_.getFunction(scriptSlot,handler.toRawUTF8()))
                        error_="Missing FRust handler "+handler;
    };
    for (const auto& iface : runtime_.definitions().interfaces) validateHandlers(iface.nodes);
    for (const auto& [id,nodes] : runtime_.definitions().composites) { (void)id; validateHandlers(nodes); }
    if (script_.getFunction(scriptSlot,"on_ui_open")) call("on_ui_open");
    update();
    return true;
}
void Session::clear()
{
    script_.unloadAll();
    runtime_.reset();
    error_.clear(); calls_=0;
    resources_.setProvider({});
    provider_={};
    if (viewport_) viewport_->PublishGameUi(surface_.worldPanels());
    surface_.repaint();
}
void Session::update()
{
    // A script that keeps something current (a server's list of worlds, say) exports on_ui_tick; it runs a few times a second.
    if (const auto now=juce::Time::getMillisecondCounter(); now-lastTick_>=250) {
        lastTick_=now;
        call("on_ui_tick");
    }
    surface_.update();
    if (viewport_) viewport_->PublishGameUi(surface_.worldPanels());
}
void Session::call(const String& name)
{
    using Handler=std::int64_t(*)(std::int64_t);
    if (const auto fn=reinterpret_cast<Handler>(script_.getFunction(scriptSlot,name.toRawUTF8()))) {
        const auto event=++calls_;
        const ScriptScope scope(this);
        (void)fn(event);
    }
}
const char* Session::returnString(String value)
{
    if (!current || returned.size()>=512) return "";
    returned.push_back(value.toStdString());
    return returned.back().c_str();
}
const char* Session::hostCall(const char* operation,const char* json)
{
    if (!current || !operation || !json) return "";
    const auto payload=String::fromUTF8(json);
    var request;
    if (payload.length()>32768 || !juce::JSON::parse(payload,request).wasOk() || !request.isObject())
        return returnString(juce::JSON::toString(failure("Invalid UI arguments."),true));
    return returnString(juce::JSON::toString(current->command(String(operation),request),true));
}
const char* Session::hostVr(const char* operation,const char* json)
{
    if (!current || !operation || !json || !current->vrBridge_) return "";
    const auto payload=String::fromUTF8(json);
    var request;
    if (payload.length()>4096 || !juce::JSON::parse(payload,request).wasOk() || !request.isObject())
        return returnString(juce::JSON::toString(failure("Invalid VR arguments."),true));
    return returnString(juce::JSON::toString(current->vrBridge_(operation,request),true));
}
const char* Session::hostEvent()
{
    auto result=object();
    if (current)
        if (const auto* e=current->runtime_.currentEvent()) {
            put(result,"instance",e->instance); put(result,"component",e->component);
            put(result,"name",e->name); put(result,"value",e->value);
        }
    return returnString(juce::JSON::toString(result,true));
}
// What an application call answered, as UI state a form can show or pass on ("$state.app.server.accounts.accounts.0.secret"):
// every text, number and Boolean field under app.<operation>.<field>, arrays as <field>.<index>.<field> with <field>.length.
void Session::publishApplicationResult(const String& prefix,const var& value,int depth)
{
    if (depth>4) return;
    if (const auto* list=value.getArray()) {
        runtime_.putValue(prefix+".length",var(list->size()));
        for (int i=0;i<list->size() && i<32;++i) publishApplicationResult(prefix+"."+String(i),list->getReference(i),depth+1);
    } else if (const auto* object=value.getDynamicObject()) {
        for (const auto& property : object->getProperties()) publishApplicationResult(prefix+"."+property.name.toString(),property.value,depth+1);
    } else if (value.isString() || value.isInt() || value.isInt64() || value.isDouble() || value.isBool()) {
        runtime_.putValue(prefix,value);
    }
}
var Session::command(const String& operation,const var& a)
{
    const auto name=text(a,"instance"), id=text(a,"component"), key=text(a,"property");
    if (operation.startsWith("app.") && applicationBridge_) {
        bool complete=true;
        const auto resolved=resolveStateTokens(runtime_,a,complete,0);
        if (!complete) return failure("A form field this call needs is empty.");
        const auto result=applicationBridge_(operation.substring(4),resolved);
        publishApplicationResult("app."+operation.substring(4),result,0);
        return result;
    }
    if (operation=="instantiate") return answer(runtime_.instantiate(text(a,"definition"),name));
    if (operation=="dispose") return answer(runtime_.destroy(name));
    // Localization (docs/LOCALIZATION.md): a language menu calls language.set; text looks a key up in the current language.
    if (operation=="language.set") return answer(localizer_.SetLanguage(text(a,"language")));
    if (operation=="language.get") return answer(localizer_.Language());
    if (operation=="language.list") return answer(get(localizer_.Describe(),"languages"));
    if (operation=="text") return answer(localizer_.Text(text(a,"key")));
    if (operation=="submit") {
        const auto arguments=a.hasProperty("arguments") ? get(a,"arguments") : get(a,"args");
        return answer(runtime_.submit(text(a,"action"),text(a,"target"),arguments));
    }
    if (operation=="state.read") return answer(runtime_.value(text(a,"key")));
    if (operation=="state.write") return answer(runtime_.putValue(text(a,"key"),get(a,"value"),flag(a,"editable",true)));

    auto* item=runtime_.find(name);
    if (!item) return failure("Unknown interface instance.");
    if (operation=="show") { item->show(flag(a,"visible",true)); return answer(true); }
    if (operation=="vr.layout") return answer(item->configureVr(a));
    if (operation=="focus") return answer(item->setFocus(id));
    if (operation=="create") {
        const auto kind=text(a,"kind");
        const auto properties=get(a,"properties");
        return answer(item->create({id,text(a,"parent"),kind,text(a,"style"),
            properties.isObject() ? properties : defaultProperties(kind),{}, {}}));
    }
    if (operation=="remove") return answer(item->destroy(id));
    if (operation=="get") {
        const auto* node=item->find(id);
        return node ? answer(get(node->properties,key.toRawUTF8())) : failure("Unknown component.");
    }
    if (operation=="set") return answer(item->set(id,key,get(a,"value")));
    if (operation=="style") return answer(item->setStyle(id,text(a,"style")));
    if (operation=="options") return answer(item->setOptions(id,text(a,"value")));
    if (operation=="listen") {
        const auto handler=text(a,"handler");
        return answer(script_.getFunction(scriptSlot,handler.toRawUTF8()) && item->putHandler(id,text(a,"event"),handler));
    }
    if (operation=="bind") return answer(item->putBinding(id,key,get(a,"binding")));
    return failure("Unknown UI operation.");
}
var Session::inspect() const
{
    auto values=surface_.inspect();
    put(values,"scriptError",error_);
    put(values,"packageError",packageError_);
    // What each "@key" text shows in the current language, as the drawing resolves it (docs/LOCALIZATION.md).
    auto shown=object();
    if (const auto* instances=get(values,"instances").getArray())
        for (const auto& instance : *instances)
            if (const auto* components=get(instance,"components").getArray())
                for (const auto& component : *components) {
                    const auto text=get(get(component,"properties"),"text").toString();
                    if (text.startsWithChar('@')) put(shown,get(instance,"id").toString()+"/"+get(component,"id").toString(),localizer_.Resolve(text));
                }
    auto localization=localizer_.Describe();
    put(localization,"shown",shown);
    put(values,"localization",localization);
    put(values,"worldTextures",viewport_ ? viewport_->GameUiTextures() : 0);
    put(values,"callbacks",static_cast<juce::int64>(calls_));
    return values;
}
var Session::inspectSummary() const
{
    auto values=surface_.inspectSummary();
    put(values,"callbacks",static_cast<juce::int64>(calls_));
    if (error_.isNotEmpty()) put(values,"scriptError",error_);
    if (packageError_.isNotEmpty()) put(values,"packageError",packageError_);
    return values;
}
bool Session::inject(const var& command)
{
    return surface_.inject(command);
}
}
