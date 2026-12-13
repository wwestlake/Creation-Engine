#include "ContentLayers.h"
#include "Deployment/ExportProfile.h"

#include <set>

namespace ce::content
{
namespace
{
namespace deploy=ce::deployment;
constexpr int maxLayerFiles=20000;
constexpr juce::int64 maxLayerFileBytes=juce::int64{512}*1024*1024;
constexpr int maxLayers=256;
const juce::StringArray kinds{"patch","dlc","mod","user"};

juce::var Strings(const juce::StringArray& values)
{
    juce::Array<juce::var> list;
    for (const auto& value : values) list.add(value);
    return list;
}

juce::String Hash(const juce::String& text)
{
    return deploy::Hash(juce::MemoryBlock(text.toRawUTF8(),text.getNumBytesAsUTF8()));
}

// A layer may replace any game resource but never another layer, its own manifest or the load order.
bool LayerPath(const juce::String& path)
{
    if (!deploy::PortablePath(path)) return false;
    if (path.startsWith("engine/games/") && path.fromFirstOccurrenceOf("engine/games/",false,false)
                                                .fromFirstOccurrenceOf("/",false,false).startsWith("layers/")) return false;
    return true;
}

LayerInfo Fail(LayerInfo info,const juce::String& problem)
{
    info.problems.add(problem);
    return info;
}
}

LayerInfo ReadLayer(const juce::String& folderId,std::shared_ptr<const LayerReader> reader)
{
    LayerInfo info;
    info.id=folderId;
    info.origin=reader ? reader->origin : juce::String{};
    info.reader=reader;
    juce::MemoryBlock manifestBytes;
    if (!reader || !reader->manifest || !reader->manifest(manifestBytes) || manifestBytes.getSize()>1024*1024)
        return Fail(info,"Layer "+folderId+" has no readable layer.json.");
    juce::var manifest;
    if (!juce::JSON::parse(manifestBytes.toString(),manifest).wasOk() || !manifest.isObject())
        return Fail(info,"Layer "+folderId+": layer.json is not a JSON object.");
    if (static_cast<int>(deploy::Get(manifest,"format"))!=layerFormat)
        return Fail(info,"Layer "+folderId+": layer.json format must be "+juce::String(layerFormat)+".");
    // The folder names the layer (the load order refers to it); the manifest must agree.
    const auto declared=deploy::ReadString(manifest,"id");
    info.name=deploy::ReadString(manifest,"name",folderId);
    info.version=deploy::ReadString(manifest,"version");
    info.kind=deploy::ReadString(manifest,"kind","mod");
    info.description=deploy::ReadString(manifest,"description");
    if (declared!=folderId || !deploy::Token(folderId,64))
        return Fail(info,"Layer folder "+folderId+": its id must be the folder name and a portable identifier.");
    if (!deploy::Token(info.version,48)) info.problems.add("Layer "+info.id+": version must be a portable identifier such as 1.0.0.");
    if (!kinds.contains(info.kind)) info.problems.add("Layer "+info.id+": kind must be patch, dlc, mod or user.");
    if (const auto requirements=deploy::Get(manifest,"requires"); requirements.isArray()) {
        for (const auto& value : *requirements.getArray()) {
            const auto id=value.toString();
            if (!deploy::Token(id,64) || id==info.id) info.problems.add("Layer "+info.id+": invalid requirement '"+id+"'.");
            else info.requirements.addIfNotAlreadyThere(id);
        }
    } else if (!deploy::Get(manifest,"requires").isVoid()) info.problems.add("Layer "+info.id+": requires must be a list of layer ids.");
    if (const auto assets=deploy::Get(manifest,"assets"); assets.isArray()) {
        for (const auto& value : *assets.getArray()) {
            creation::assets::AssetDescriptor descriptor;
            if (!creation::assets::fromVar(value,descriptor) || descriptor.id.isEmpty() || !LayerPath(descriptor.logicalPath))
                info.problems.add("Layer "+info.id+": an asset entry is invalid (it needs an id and a game logical path).");
            else info.assets.add(descriptor);
        }
    }

    const auto files=reader->files ? reader->files() : juce::StringArray{};
    if (files.size()>maxLayerFiles) return Fail(info,"Layer "+info.id+" has more than "+juce::String(maxLayerFiles)+" files.");
    juce::String canonical=deploy::Hash(manifestBytes)+"\n";
    auto sorted=files;
    sorted.sort(false);
    for (const auto& path : sorted) {
        if (!LayerPath(path)) { info.problems.add("Layer "+info.id+": unsafe file path "+path+"."); continue; }
        juce::MemoryBlock bytes;
        if (!reader->read(path,bytes) || static_cast<juce::int64>(bytes.getSize())>maxLayerFileBytes) {
            info.problems.add("Layer "+info.id+": cannot read "+path+".");
            continue;
        }
        const auto digest=deploy::Hash(bytes);
        info.files.emplace(path,digest);
        canonical+=path+"\n"+digest+"\n";
    }
    if (info.files.empty() && info.assets.isEmpty()) info.problems.add("Layer "+info.id+" provides no files.");
    info.digest=Hash(canonical);
    return info;
}

juce::String ProjectLayerRoot(const project::GameDocumentInfo& game) { return "engine/games/"+game.id+"/layers/"; }

std::vector<LayerInfo> ProjectLayers(const assets::GameResources& base,const project::GameDocumentInfo& game)
{
    std::vector<LayerInfo> result;
    if (!base || !base.entries || game.id.isEmpty()) return result;
    const auto root=ProjectLayerRoot(game);
    const auto all=std::make_shared<juce::StringArray>(base.entries());
    std::set<juce::String> ids;
    for (const auto& path : *all) {
        if (!path.startsWith(root) || !path.endsWith(juce::String("/")+layerManifestName)) continue;
        const auto id=path.substring(root.length()).upToFirstOccurrenceOf("/",false,false);
        if (path==root+id+"/"+layerManifestName) ids.insert(id);
    }
    for (const auto& id : ids) {
        if (static_cast<int>(result.size())>=maxLayers) break;
        auto reader=std::make_shared<LayerReader>();
        const auto folder=root+id+"/", filesRoot=folder+"files/";
        reader->origin="project:"+folder;
        reader->manifest=[base,path=folder+layerManifestName](juce::MemoryBlock& data){ return base.read(path,data); };
        reader->files=[all,filesRoot] {
            juce::StringArray out;
            for (const auto& entry : *all) if (entry.startsWith(filesRoot)) out.add(entry.substring(filesRoot.length()));
            return out;
        };
        reader->read=[base,filesRoot](const juce::String& path,juce::MemoryBlock& data){ return base.read(filesRoot+path,data); };
        result.push_back(ReadLayer(id,std::move(reader)));
    }
    return result;
}

juce::MemoryBlock EncodeLoadOrder(const juce::StringArray& order)
{
    auto value=deploy::Object();
    deploy::Put(value,"format",layerFormat);
    deploy::Put(value,"enabled",Strings(order));
    const auto text=juce::JSON::toString(value);
    return {text.toRawUTF8(),text.getNumBytesAsUTF8()};
}

bool DecodeLoadOrder(const juce::MemoryBlock& bytes,juce::StringArray& order,juce::String& error)
{
    juce::var value;
    order.clear();
    if (!juce::JSON::parse(bytes.toString(),value).wasOk() || !value.isObject() ||
        static_cast<int>(deploy::Get(value,"format"))!=layerFormat || !deploy::Get(value,"enabled").isArray()) {
        error="The content layer load order is not {\"format\":1,\"enabled\":[...]}.";
        return false;
    }
    for (const auto& id : *deploy::Get(value,"enabled").getArray()) order.add(id.toString());
    return true;
}

bool ProjectLoadOrder(const assets::GameResources& base,const project::GameDocumentInfo& game,juce::StringArray& order,
                      juce::String& error)
{
    order.clear();
    juce::MemoryBlock bytes;
    if (!base || !base.read(ProjectLayerRoot(game)+loadOrderName,bytes)) return true;
    return DecodeLoadOrder(bytes,order,error);
}

std::vector<LayerInfo> FolderLayers(const juce::Array<juce::File>& roots)
{
    std::vector<LayerInfo> result;
    for (const auto& root : roots) {
        if (!root.isDirectory()) continue;
        for (const auto& folder : root.findChildFiles(juce::File::findDirectories,false)) {
            if (!folder.getChildFile(layerManifestName).existsAsFile()) continue;
            if (static_cast<int>(result.size())>=maxLayers) return result;
            auto reader=std::make_shared<LayerReader>();
            const auto files=folder.getChildFile("files");
            reader->origin=folder.getFullPathName();
            reader->manifest=[file=folder.getChildFile(layerManifestName)](juce::MemoryBlock& data){ return file.loadFileAsData(data); };
            reader->files=[files] {
                juce::StringArray out;
                if (!files.isDirectory()) return out;
                for (const auto& file : files.findChildFiles(juce::File::findFiles,true))
                    out.add(file.getRelativePathFrom(files).replaceCharacter('\\','/'));
                return out;
            };
            reader->read=[files](const juce::String& path,juce::MemoryBlock& data) {
                if (!LayerPath(path)) return false;
                const auto file=files.getChildFile(path);
                return file.isAChildOf(files) && file.getSize()<=maxLayerFileBytes && file.loadFileAsData(data);
            };
            result.push_back(ReadLayer(folder.getFileName(),std::move(reader)));
        }
    }
    return result;
}

Stack Compose(const assets::GameResources& base,std::vector<LayerInfo> available,const juce::StringArray& enabled,
              const juce::String& baseContent,const juce::String& orderSource)
{
    Stack stack;
    stack.available=std::move(available);
    stack.enabled=enabled;
    stack.baseContent=baseContent;
    stack.content=baseContent;
    stack.orderSource=orderSource;
    std::map<juce::String,int> byId;
    for (int i=0;i<static_cast<int>(stack.available.size());++i) {
        const auto& layer=stack.available[static_cast<size_t>(i)];
        if (!byId.emplace(layer.id,i).second)
            stack.problems.add("Two layers are named "+layer.id+" ("+stack.available[static_cast<size_t>(byId[layer.id])].origin+
                               " and "+layer.origin+"). Remove one.");
    }
    std::vector<const LayerInfo*> order;
    std::set<juce::String> loaded;
    for (const auto& id : enabled) {
        const auto found=byId.find(id);
        if (found==byId.end()) { stack.problems.add("The load order names "+id+", which is not installed."); continue; }
        if (loaded.contains(id)) { stack.problems.add("The load order names "+id+" twice."); continue; }
        const auto& layer=stack.available[static_cast<size_t>(found->second)];
        for (const auto& problem : layer.problems) stack.problems.add(problem);
        for (const auto& requirement : layer.requirements)
            if (!loaded.contains(requirement))
                stack.problems.add(layer.id+" requires "+requirement+", which must be enabled before it in the load order.");
        loaded.insert(id);
        order.push_back(&layer);
    }
    if (!base) stack.problems.add("The base game content is not available.");
    if (order.empty() || !stack.ok()) {
        stack.resources=stack.ok() ? base : assets::GameResources{};
        return stack;
    }

    std::set<juce::String> baseEntries;
    if (base.entries) for (const auto& path : base.entries()) baseEntries.insert(path);
    struct Source { const LayerInfo* layer; juce::String digest; };
    std::map<juce::String,std::vector<Source>> providers;
    for (const auto* layer : order) {
        stack.identities.add(layer->Identity());
        for (const auto& [path,digest] : layer->files) providers[path].push_back({layer,digest});
    }
    auto winners=std::make_shared<std::map<juce::String,std::pair<std::shared_ptr<const LayerReader>,juce::String>>>();
    for (const auto& [path,sources] : providers) {
        const auto& top=sources.back();
        winners->emplace(path,std::make_pair(top.layer->reader,top.digest));
        (baseEntries.contains(path) ? stack.overridden : stack.added).add(path);
        if (sources.size()>1) {
            Conflict conflict{path,top.layer->id,{}};
            for (size_t i=0;i+1<sources.size();++i) conflict.overridden.add(sources[i].layer->id);
            stack.conflicts.push_back(std::move(conflict));
        }
    }

    // The catalog: the base's entries, then each layer's in load order; a later entry with the same id replaces an earlier one.
    auto catalog=std::make_shared<creation::assets::AssetCatalog>();
    if (base.catalog) *catalog=*base.catalog;
    std::map<juce::String,juce::String> assetOwner;
    for (const auto* layer : order) {
        for (const auto& descriptor : layer->assets) {
            if (!winners->contains(descriptor.logicalPath) && !baseEntries.contains(descriptor.logicalPath)) {
                stack.problems.add("Layer "+layer->id+": asset "+descriptor.id+" names "+descriptor.logicalPath+", which no layer or base provides.");
                continue;
            }
            bool replaced=false;
            for (auto& existing : catalog->assets)
                if (existing.id==descriptor.id && existing.versionId==descriptor.versionId) { existing=descriptor; replaced=true; }
            if (!replaced) catalog->assets.add(descriptor);
            const auto key="asset:"+descriptor.id+(descriptor.versionId.isEmpty() ? juce::String{} : "@"+descriptor.versionId);
            if (const auto previous=assetOwner.find(key); previous!=assetOwner.end())
                stack.conflicts.push_back({key,layer->id,{previous->second}});
            assetOwner[key]=layer->id;
        }
    }
    if (!stack.ok()) { stack.resources={}; return stack; }
    stack.content=Hash(baseContent+"\n"+stack.identities.joinIntoString("\n"));

    auto added=std::make_shared<juce::StringArray>(stack.added);
    stack.resources={
        catalog,
        [base,winners](const juce::String& path,juce::MemoryBlock& data) {
            if (const auto found=winners->find(path); found!=winners->end())
                // The bytes the stack was composed from: a layer file changed on disk since is refused, not used.
                return found->second.first->read(path,data) && deploy::Hash(data)==found->second.second;
            return base.read(path,data);
        },
        [base,added] {
            auto paths=base.entries ? base.entries() : juce::StringArray{};
            paths.addArray(*added);
            return paths;
        },
        base.pack,
        base.packEntries
    };
    return stack;
}

juce::StringArray ParseLayersOption(const juce::String& option)
{
    juce::StringArray order;
    if (option.trim()!="none") order=juce::StringArray::fromTokens(option,",","");
    order.trim();
    order.removeEmptyStrings();
    return order;
}

Stack ProjectStack(const assets::GameResources& base,const project::GameDocumentInfo& game,const juce::String& layersOption)
{
    juce::StringArray order;
    juce::String error;
    bool read=true;
    juce::String source="project:"+ProjectLayerRoot(game)+loadOrderName;
    if (layersOption.isNotEmpty()) { order=ParseLayersOption(layersOption); source="--layers"; }
    else read=ProjectLoadOrder(base,game,order,error);
    auto stack=Compose(base,ProjectLayers(base,game),order,{},source);
    if (!read) { stack.problems.add(error); stack.resources={}; }
    return stack;
}

Stack InstalledStack(const assets::GameResources& base,const juce::String& baseContent,const juce::Array<juce::File>& roots,
                     const juce::String& layersOption)
{
    juce::StringArray order;
    juce::String source="none", error;
    if (layersOption.isNotEmpty()) {
        source="--layers";
        order=ParseLayersOption(layersOption);
    } else {
        for (int i=roots.size()-1;i>=0;--i) {
            const auto file=roots[i].getChildFile(loadOrderName);
            if (!file.existsAsFile()) continue;
            juce::MemoryBlock bytes;
            if (!file.loadFileAsData(bytes) || !DecodeLoadOrder(bytes,order,error)) {
                auto stack=Compose(base,FolderLayers(roots),{},baseContent,file.getFullPathName());
                stack.problems.add(error.isEmpty() ? "Cannot read "+file.getFullPathName()+"." : error);
                stack.resources={};
                return stack;
            }
            source=file.getFullPathName();
            break;
        }
    }
    return Compose(base,FolderLayers(roots),order,baseContent,source);
}

juce::var Stack::Report() const
{
    auto result=deploy::Object();
    deploy::Put(result,"ok",ok());
    deploy::Put(result,"enabled",Strings(enabled));
    deploy::Put(result,"identities",Strings(identities));
    deploy::Put(result,"orderSource",orderSource);
    deploy::Put(result,"baseContent",baseContent);
    deploy::Put(result,"content",content);
    juce::Array<juce::var> layers;
    for (const auto& layer : available) {
        auto row=deploy::Object();
        deploy::Put(row,"id",layer.id); deploy::Put(row,"name",layer.name); deploy::Put(row,"version",layer.version);
        deploy::Put(row,"kind",layer.kind); deploy::Put(row,"origin",layer.origin); deploy::Put(row,"digest",layer.digest);
        deploy::Put(row,"files",static_cast<int>(layer.files.size())); deploy::Put(row,"assets",layer.assets.size());
        deploy::Put(row,"requires",Strings(layer.requirements));
        deploy::Put(row,"enabled",enabled.contains(layer.id));
        deploy::Put(row,"position",enabled.indexOf(layer.id));
        deploy::Put(row,"problems",Strings(layer.problems));
        if (layer.description.isNotEmpty()) deploy::Put(row,"description",layer.description);
        layers.add(row);
    }
    deploy::Put(result,"layers",layers);
    juce::Array<juce::var> conflictRows;
    for (const auto& conflict : conflicts) {
        auto row=deploy::Object();
        deploy::Put(row,"path",conflict.path); deploy::Put(row,"winner",conflict.winner);
        deploy::Put(row,"overridden",Strings(conflict.overridden));
        conflictRows.add(row);
    }
    deploy::Put(result,"conflicts",conflictRows);
    deploy::Put(result,"overridden",Strings(overridden));
    deploy::Put(result,"added",Strings(added));
    deploy::Put(result,"problems",Strings(problems));
    return result;
}

juce::String Stack::Summary() const
{
    if (!ok()) return Error();
    if (enabled.isEmpty()) return "Content layers: none (base game only).";
    juce::StringArray names;
    for (const auto& id : enabled)
        for (const auto& layer : available)
            if (layer.id==id) names.add(layer.id+" "+layer.version);
    auto text="Content layers: "+names.joinIntoString(", ")+"; "+juce::String(overridden.size())+" replaced, "+
              juce::String(added.size())+" added";
    if (conflicts.empty()) return text+", no conflicts.";
    juce::StringArray details;
    for (const auto& conflict : conflicts)
        details.add(conflict.path+" ("+conflict.winner+" over "+conflict.overridden.joinIntoString(", ")+")");
    return text+", "+juce::String(static_cast<int>(conflicts.size()))+" conflict(s): "+details.joinIntoString("; ")+".";
}
}
