#include "Exporter.h"
#include "Runtime/ScriptPrecompile.h"
#include "GameUi/GameUi.h"
#include "Material/GpuTexture.h"
#include "Material/MaterialAssets.h"
#include "Gameplay/GameplayProtocol.h"
#include "Gameplay/SpatialWorld.h"
#include "Deployment/ReferenceScan.h"
#include "Deployment/ExportRules.h"
#include <creation/services/SuiteVfsServiceClient.h>
#include <algorithm>
#include <chrono>
#include <map>
#include <set>

namespace ce::deployment
{
namespace
{
using juce::String;
using juce::MemoryBlock;
using Read=std::function<bool(MemoryBlock&)>;
using Clock=std::chrono::steady_clock;
constexpr auto maximumEntry=juce::int64{512}*1024*1024;
constexpr auto maximumContent=juce::int64{3}*1024*1024*1024;
constexpr auto maximumEntries=20000;

MemoryBlock Bytes(const String& s) { return {s.toRawUTF8(),s.getNumBytesAsUTF8()}; }
String Normalize(const String& path) { return path.replaceCharacter('\\','/'); }

bool PrivatePath(const String& path)
{
    for (const auto& name : juce::StringArray::fromTokens(path.toLowerCase(),"/","")) {
        if (name=="secrets" || name=="exports" || name=="credentials" || name=="config.private" ||
            name.contains("credential") || name.contains("secret") || name.contains("private-key") ||
            name.endsWith(".pem") || name.endsWith(".key") || name.endsWith(".pfx") ||
            name.endsWith(".pdb") || name.endsWith(".exe") || name.endsWith(".dll")) return true;
    }
    return false;
}

bool AddRead(std::map<String,Read>& entries, const String& path, Read read,String& error)
{
    if (!PortablePath(path) || PrivatePath(path)) {
        error="The export cannot include "+path+".";
        return false;
    }
    entries.try_emplace(path,std::move(read));
    return true;
}

bool ReadPackResource(const assets::GameResources& resources,const String& id,const String& version,
                      const String& relative,MemoryBlock& bytes)
{
    if (!resources.pack(id,version,relative,bytes)) return false;
    if (relative.endsWithIgnoreCase(".character.json")) {
        auto definition=juce::JSON::parse(bytes.toString());
        if (auto* properties=definition.getDynamicObject();
            properties && juce::File::isAbsolutePath(ReadString(definition,"source"))) {
            properties->removeProperty("source");
            bytes=Bytes(juce::JSON::toString(definition,false));
        }
    }
    return true;
}

struct Discovery {
    const ExportRequest& request;
    const assets::GameResources resources=request.resources ? request.resources : assets::ProjectResources(request.project);
    const juce::StringArray projectPaths=resources.entries ? resources.entries() : juce::StringArray{};
    std::map<String,Read> items;
    creation::assets::AssetCatalog catalog;
    std::set<String> assetsSeen;
    std::set<String> packs;
    std::map<String,std::set<String>> packAssets;
    std::map<String,creation::assets::AssetDescriptor> behaviorPods;
    // Why each resource is packaged: the first thing that needed it. Written to metadata/export-manifest.json.
    std::map<String,String> origins;
    String origin{"authored game content"};

    // Profile exclusions (docs/EXPORT_DEPENDENCY_RESOLUTION.md, "Exclusions"; precedence in ExportRules.h).
    // `optional` is true while sweeping content nobody asked for by name (authored folders, include directories,
    // neighbour files of a model): an excluded item is then skipped and recorded. Anywhere else the item is required, so
    // an exclusion that matches it is a conflict that fails the export with every conflict listed.
    std::vector<std::string> excludeRules;
    bool optional=false;
    std::map<String,String> excluded;    // item -> rule that excluded it (written to the export manifest)
    std::map<String,String> conflicts;   // item -> message
    std::map<String,const creation::assets::AssetDescriptor*> descriptorByPath;

    void prepareExclusions()
    {
        for (const auto& rule : request.profile.exclude) excludeRules.push_back(rule.toStdString());
        if (excludeRules.empty() || !resources.catalog) return;
        for (const auto& descriptor : resources.catalog->assets) descriptorByPath.emplace(descriptor.logicalPath,&descriptor);
    }
    // The exclude rule matching a resource key (by path, or as the catalog asset stored there), or empty.
    String excludedBy(const String& key) const
    {
        if (excludeRules.empty()) return {};
        if (const auto* rule=rules::FirstPathMatch(excludeRules,key.toStdString())) return *rule;
        if (const auto found=descriptorByPath.find(key); found!=descriptorByPath.end())
            if (const auto* rule=rules::FirstAssetMatch(excludeRules,found->second->id.toStdString(),found->second->versionId.toStdString())) return *rule;
        return {};
    }
    void conflict(const String& item,const String& rule)
    {
        conflicts.try_emplace(item,"\""+item+"\" is required by "+origin+" but the export profile excludes it (rule \""+rule+"\").");
    }

    bool path(const String& key,String& error)
    {
        if (!projectPaths.contains(key)) { error="Missing authored resource "+key+"."; return false; }
        if (const auto rule=excludedBy(key); rule.isNotEmpty()) {
            if (optional) excluded.try_emplace("project/"+key,rule); else conflict(key,rule);
            return true;
        }
        if (!AddRead(items,"project/"+key,[this,key](auto& data){return resources.read(key,data);},error)) return false;
        origins.try_emplace("project/"+key,origin);
        return true;
    }

    static bool Scannable(const String& key)
    {
        const auto lower=key.toLowerCase();
        for (const auto* extension : {".json",".objdef",".frgraph",".xml",".scene",".frust",".txt"})
            if (lower.endsWith(extension)) return true;
        return false;
    }

    // Dependency discovery for references no static schema names. Authored text (object definitions, material graphs, scenes,
    // item and equipment catalogs, scripts) is scanned for (1) catalog references `asset:<id>[@<version>]`, which must
    // resolve, and (2) the names of registered object definitions and materials, which is how gameplay data and object
    // definitions address them at run time. Everything found is added with its own dependencies and scanned in turn; the
    // asset identity set makes this safe against cycles and duplicates. The origin of each resource is recorded.
    bool resolveReferences(String& error)
    {
        if (!resources.catalog) return true;
        std::map<String,std::vector<const creation::assets::AssetDescriptor*>> byName;
        for (const auto& descriptor : resources.catalog->assets) {
            if (descriptor.kind!=creation::assets::AssetKind::objectDefinition && descriptor.kind!=creation::assets::AssetKind::material) continue;
            if (PrivatePath(descriptor.logicalPath)) continue;
            const auto stem=descriptor.logicalPath.fromLastOccurrenceOf("/",false,false).upToLastOccurrenceOf(".",false,false).toLowerCase();
            for (const auto& name : {descriptor.displayName.toLowerCase(),stem}) {
                if (name.length()<3) continue;
                auto& list=byName[name];
                if (std::find(list.begin(),list.end(),&descriptor)==list.end()) list.push_back(&descriptor);
            }
        }
        std::set<String> scanned;
        for (;;) {
            std::vector<String> pending;
            for (const auto& entry : items) if (!scanned.count(entry.first) && Scannable(entry.first)) pending.push_back(entry.first);
            if (pending.empty()) return true;
            for (const auto& key : pending) {
                scanned.insert(key);
                MemoryBlock data;
                if (!items.at(key)(data) || data.getSize()>16*1024*1024) continue;
                const std::string text(static_cast<const char*>(data.getData()),data.getSize());
                const auto where=key.startsWith("project/") ? key.substring(8) : key;
                std::set<std::string> references;
                std::set<std::string> names;
                ScanReferences(text,references,[&](const std::string& name){names.insert(name);});
                origin="reference in "+where;
                for (const auto& referenceText : references) {
                    const String reference(referenceText);
                    const auto* found=reference.containsChar('@')
                        ? resources.find(reference.upToFirstOccurrenceOf("@",false,false),reference)
                        : assets::FindReferencedAsset(resources.catalog.get(),reference);
                    if (!found) { error="The required asset "+reference+" referenced by "+where+" is not in the project."; return false; }
                    if (!asset(found,error)) return false;
                }
                origin="name reference in "+where;
                for (const auto& name : names) {
                    const auto found=byName.find(String(name));
                    if (found!=byName.end())
                        for (const auto* descriptor : found->second) if (!asset(descriptor,error)) return false;
                }
            }
        }
    }
    bool asset(const creation::assets::AssetDescriptor* descriptor,String& error)
    {
        if (!descriptor) { error="An authored asset reference could not be resolved."; return false; }
        if (!excludeRules.empty())
            if (const auto* rule=rules::FirstAssetMatch(excludeRules,descriptor->id.toStdString(),descriptor->versionId.toStdString())) {
                if (!optional) { conflict(descriptor->logicalPath,*rule); return true; }
                excluded.try_emplace("project/"+descriptor->logicalPath,*rule);
                return true;
            }
        const auto identity=descriptor->versionId.isEmpty() ? descriptor->id : descriptor->versionId;
        if (!assetsSeen.insert(identity).second) return true;
        if (!path(descriptor->logicalPath,error)) return false;
        auto published=*descriptor;
        published.sourceApp.clear(); published.sourceTool.clear();
        published.externalSourcePath.clear(); published.importSettings.clear(); published.details.clear();
        catalog.assets.add(std::move(published));
        for (const auto& dependency : descriptor->dependencies) {
            const auto* linked=resources.find(dependency.assetId,dependency.versionId);
            if (!linked) { error="Missing dependency "+dependency.assetId+" required by "+descriptor->displayName+"."; return false; }
            if (!asset(linked,error)) return false;
        }
        // A texture travels with its compressed form (docs/ASSET_PIPELINE.md) when the project has one, so the game uploads that.
        if (material::IsImageTextureAsset(*descriptor) && resources.catalog)
            if (const auto* compressed=material::FindGpuTexture(*resources.catalog,*descriptor); compressed && !asset(compressed,error)) return false;
        if (descriptor->logicalPath.endsWithIgnoreCase(".gltf") || descriptor->logicalPath.endsWithIgnoreCase(".obj")) {
            const auto folder=descriptor->logicalPath.upToLastOccurrenceOf("/",true,false);
            if (descriptor->logicalPath.endsWithIgnoreCase(".gltf")) {
                MemoryBlock gltf;
                if (!resources.read(descriptor->logicalPath,gltf)) {
                    error="Missing glTF source "+descriptor->logicalPath+".";
                    return false;
                }
                const auto document=juce::JSON::parse(gltf.toString());
                if (!document.isObject()) { error="Invalid glTF source "+descriptor->logicalPath+"."; return false; }
                for (const auto* group : {"buffers","images"}) {
                    const auto references=Get(document,group);
                    if (!references.isArray()) continue;
                    for (const auto& row : *references.getArray()) {
                        const auto uri=ReadString(row,"uri");
                        if (uri.isEmpty() || uri.startsWith("data:")) continue;
                        const auto resource=juce::URL::removeEscapeChars(uri);
                        if (!PortablePath(resource) || !path(folder+resource,error)) {
                            if (error.isEmpty()) error="Nonportable glTF dependency "+uri+".";
                            return false;
                        }
                    }
                }
            }
            const auto wasOptional=optional;
            optional=true;
            for (const auto& neighbour : projectPaths)
                if (neighbour.startsWith(folder) && neighbour!=descriptor->logicalPath && !PrivatePath(neighbour) &&
                    !path(neighbour,error)) { optional=wasOptional; return false; }
            optional=wasOptional;
        }
        return true;
    }

    bool uiResource(const String& value,String& error)
    {
        if (value.isEmpty()) return true;
        if (value.startsWith(assets::assetReferencePrefix))
            return asset(assets::FindReferencedAsset(resources.catalog.get(),value),error);
        if (value.startsWith("pack/")) {
            const auto parts=juce::StringArray::fromTokens(value,"/","");
            if (parts.size()<4) { error="Invalid pack resource "+value+"."; return false; }
            const auto pack=parts[1]+"/"+parts[2];
            MemoryBlock data;
            if (!packs.contains(pack) || !resources.pack(parts[1],parts[2],value.substring(pack.length()+6),data)) {
                error="Missing pinned pack resource "+value+".";
                return false;
            }
            return true;
        }
        return path(request.game.assetRoot()+value,error);
    }

    bool uiFields(const juce::var& value,String& error)
    {
        if (const auto* object=value.getDynamicObject()) {
            for (const auto& field : object->getProperties()) {
                const auto key=field.name.toString();
                if (field.value.isString() && (key=="image" || key=="texture" || key=="font" || key=="icon")) {
                    if (!uiResource(field.value.toString(),error)) return false;
                } else if (!uiFields(field.value,error)) return false;
            }
        } else if (const auto* array=value.getArray()) {
            for (const auto& field : *array) if (!uiFields(field,error)) return false;
        }
        return true;
    }

    bool inspectUi(const String& key,String& error)
    {
        MemoryBlock data;
        gameui::Definition definition;
        if (!resources.read(key,data) || !gameui::decode(data.toString(),definition,error)) {
            if (error.isEmpty()) error="Could not read UI definition "+key+".";
            return false;
        }
        return uiResource(definition.script,error) && uiFields(juce::JSON::parse(data.toString()),error);
    }

    bool entity(const juce::ValueTree& node,String& error)
    {
        if (node.hasType("Entity")) {
            const auto mesh=node.getProperty("meshAssetId").toString();
            const auto version=node.getProperty("meshAssetVersionId").toString();
            const auto pack=node.getProperty("meshPackId").toString();
            const auto pinned=node.getProperty("meshPackVersion").toString();
            if (mesh.isNotEmpty() && pack.isNotEmpty()) {
                const auto declared=packAssets.find(pack+"/"+pinned);
                if (declared==packAssets.end() || !declared->second.contains(mesh)) {
                    error="The authored mesh "+mesh+" is absent from its pinned pack.";
                    return false;
                }
            }
            if (pack.isEmpty() && mesh.isNotEmpty() && version.isNotEmpty() && !asset(resources.find(mesh,version),error)) return false;
        }
        if (node.hasType("Decal")) {
            // A decal's image (`asset:<id or version id>`).
            const auto texture=node.getProperty("texture").toString();
            if (texture.isNotEmpty()) {
                const auto resolved=material::ResolveTextureReference(resources,texture.toStdString());
                if (!resolved.ok()) { error="Decal texture "+texture+": "+juce::String(resolved.problem); return false; }
                if (resolved.asset && !asset(&*resolved.asset,error)) return false;
            }
        }
        if (node.hasType("ParticleEmitter")) {
            // A particle emitter's mesh model (asset or version id) and sprite image (`asset:<id or version id>`).
            const auto mesh=node.getProperty("mesh").toString();
            if (mesh.isNotEmpty()) {
                const auto* descriptor=resources.find(mesh);
                if (!descriptor && resources.catalog) descriptor=resources.catalog->findByVersionId(mesh);
                if (!asset(descriptor,error)) { error="Particle emitter mesh "+mesh+": "+error; return false; }
            }
            const auto texture=node.getProperty("texture").toString();
            if (texture.isNotEmpty()) {
                const auto resolved=material::ResolveTextureReference(resources,texture.toStdString());
                if (!resolved.ok()) { error="Particle emitter texture "+texture+": "+juce::String(resolved.problem); return false; }
                if (resolved.asset && !asset(&*resolved.asset,error)) return false;
            }
        }
        if (node.hasType("Behavior")) {
            const auto name=node.getProperty("podId").toString();
            if (name.isNotEmpty()) {
                const auto pod=behaviorPods.find(name);
                if (pod==behaviorPods.end()) { error="Missing FRust Behavior Pod "+name+"."; return false; }
                if (!asset(&pod->second,error)) return false;
            }
        }
        for (const auto part : node) if (!entity(part,error)) return false;
        return true;
    }

    bool collectPackReferences(const juce::ValueTree& node,String& error)
    {
        if (node.hasType("Entity")) {
            const auto id=node.getProperty("meshPackId").toString();
            const auto version=node.getProperty("meshPackVersion").toString();
            if (id.isNotEmpty()) {
                if (!Token(id) || !Token(version)) { error="An authored scene has an invalid mesh pack reference."; return false; }
                packs.insert(id+"/"+version);
            }
        }
        for (const auto child : node) if (!collectPackReferences(child,error)) return false;
        return true;
    }

    bool scan(String& error)
    {
        if (!resources || projectPaths.isEmpty()) { error="Could not read the selected game's VFS."; return false; }
        for (const auto& p : request.game.requiredPacks) {
            if (!Token(p.packId) || !Token(p.version)) { error="Invalid required asset pack."; return false; }
            packs.insert(p.packId+"/"+p.version);
        }
        if (request.game.inputMappingPackId.isNotEmpty()) {
            if (!Token(request.game.inputMappingPackId) || !Token(request.game.inputMappingPackVersion)) {
                error="Invalid input-mapping pack reference."; return false;
            }
            packs.insert(request.game.inputMappingPackId+"/"+request.game.inputMappingPackVersion);
            MemoryBlock mapping;
            if (!resources.pack(request.game.inputMappingPackId,request.game.inputMappingPackVersion,
                                request.game.inputMappingEntryPath,mapping)) {
                error="The pinned default input mapping is missing."; return false;
            }
        }
        std::vector<juce::ValueTree> sceneStates;
        for (const auto& scene : request.game.scenes) {
            const auto key=request.game.scenePath(scene.id);
            juce::ValueTree state;
            MemoryBlock data;
            if (!path(key,error)) return false;
            if (!resources.read(key,data)) { error="Could not read authored scene "+scene.name+"."; return false; }
            if (!project::EngineGameDocumentStore::decodeScene(data,scene,state,error) || !collectPackReferences(state,error))
                return false;
            sceneStates.push_back(std::move(state));
        }
        if (!packs.empty()) {
            creation::services::SuiteVfsServiceClient service;
            juce::StringArray all;
            if (!resources.packEntries && (!service.discover() || !service.listEntries(all))) {
                error="Could not enumerate pinned asset packs.";
                return false;
            }
            for (const auto& pair : packs) {
                const auto id=pair.upToFirstOccurrenceOf("/",false,false), version=pair.fromFirstOccurrenceOf("/",false,false);
                const auto prefix=assets::AssetPackStore::vfsRoot(id,version)+"/";
                assets::AssetPackStore::Manifest pack;
                MemoryBlock manifest;
                if (!resources.pack(id,version,"pack.json",manifest)) {
                    error="The pinned asset pack "+pair+" is unavailable.";
                    return false;
                }
                if (!assets::AssetPackStore::decodeManifest(manifest,pack,error) || pack.id!=id || pack.version!=version)
                    return false;
                auto files=resources.packEntries ? resources.packEntries(id,version) : juce::StringArray{};
                if (!resources.packEntries)
                    for (auto key : all) {
                        if (key.startsWith("suite/")) key=key.substring(6);
                        if (key.startsWith(prefix)) files.add(key.substring(prefix.length()));
                    }
                std::set<String> found;
                for (const auto& relative : files) {
                    if (PrivatePath(relative)) continue;
                    found.insert(relative);
                    if (!AddRead(items,"packs/"+pair+"/"+relative,[this,id,version,relative](auto& bytes) {
                            return ReadPackResource(resources,id,version,relative,bytes);
                        },error)) return false;
                }
                if (!found.contains("pack.json")) { error="The pack "+pair+" is missing its manifest."; return false; }
                for (const auto& entry : pack.assets) {
                    packAssets[pair].insert(entry.id);
                    if (entry.payload.isNotEmpty() && !found.contains(entry.payload)) {
                        error="The pinned pack "+pair+" is missing "+entry.payload+".";
                        return false;
                    }
                }
            }
        }
        if (resources.catalog)
            for (const auto& descriptor : resources.catalog->query({creation::assets::AssetKind::pod}))
                behaviorPods.try_emplace(descriptor.displayName,descriptor);
        if (request.game.inputMappingAssetId.isNotEmpty() &&
            !asset(resources.find(request.game.inputMappingAssetId,request.game.inputMappingAssetVersionId),error)) return false;
        for (const auto& state : sceneStates) if (!entity(state,error)) return false;
        const auto gameRoot=request.game.assetRoot(), codeRoot=request.game.codeRoot();
        // Everything registered under the game's own folders ships by default. Nothing asked for it by name, so an exclusion may drop it.
        optional=true;
        if (resources.catalog)
            for (const auto& descriptor : resources.catalog->assets)
                if ((descriptor.logicalPath.startsWith(gameRoot) || descriptor.logicalPath.startsWith(codeRoot)) &&
                    !PrivatePath(descriptor.logicalPath) && !asset(&descriptor,error)) return false;
        optional=false;
        // Registered audio assets are exported wherever their publisher stored them (Djehuti Station renders outside the game
        // roots). Scripts name them at run time by asset:<id>, which no static scan can see, so every registered audio asset
        // of the project travels with the game.
        optional=true;
        if (resources.catalog)
            for (const auto& descriptor : resources.catalog->query({creation::assets::AssetKind::audio}))
                if (!PrivatePath(descriptor.logicalPath) && !asset(&descriptor,error)) return false;
        optional=false;
        // Material graphs are exported with every texture they reference. A graph whose reference does not resolve would ship a
        // material that cannot render, so it stops the export and says which material and which reference.
        {
            const auto materials=material::LoadMaterialLibrary(resources);
            for (const auto& loaded : materials.materials) {
                if (!loaded.asset.logicalPath.startsWith(gameRoot)) continue;
                if (excluded.count("project/"+loaded.asset.logicalPath)) continue;   // an excluded material needs none of its textures
                if (!loaded.problems.empty()) {
                    error="The material \""+loaded.name+"\" cannot be exported: "+juce::String(loaded.problems.front())+
                          (loaded.problems.size()>1 ? " (and "+juce::String(static_cast<int>(loaded.problems.size())-1)+" more)." : juce::String());
                    return false;
                }
                for (const auto& reference : loaded.references)
                    if (!asset(reference.asset ? resources.find(reference.asset->id,reference.asset->versionId) : nullptr,error)) return false;
            }
        }
        optional=true;
        for (const auto& key : projectPaths) {
            if ((!key.startsWith(gameRoot) && !key.startsWith(codeRoot)) || PrivatePath(key)) continue;
            if (!path(key,error)) return false;
        }
        optional=false;
        for (const auto& p : {request.profile.startup, request.profile.icon})
            if (!p.isEmpty() && !path(gameRoot+p,error)) return false;
        for (const auto& key : {gameRoot+"ui/interfaces.json",gameRoot+request.profile.startup})
            if (items.contains("project/"+key) && !inspectUi(key,error)) return false;
        for (const auto& rule : request.profile.include) {
            origin="explicit include rule "+rule;
            if (rule.startsWith(assets::assetReferencePrefix)) {
                if (!asset(assets::FindReferencedAsset(resources.catalog.get(),rule),error)) return false;
                continue;
            }
            if (!rule.endsWithChar('/')) {
                if (!path(rule,error)) return false;
                continue;
            }
            bool matched=false;
            optional=true;
            for (const auto& key : projectPaths)
                if (key.startsWith(rule) && !PrivatePath(key)) {
                    if (!path(key,error)) return false;
                    matched=true;
                }
            optional=false;
            if (!matched) { error="The explicit resource directory is empty or unavailable: "+rule; return false; }
        }
        if (!resolveReferences(error)) return false;
        if (!conflicts.empty()) {
            error="The export profile excludes content the game requires ("+String(static_cast<int>(conflicts.size()))+"). Remove the exclusion or stop referencing the asset:";
            int shown=0;
            for (const auto& [item,message] : conflicts) {
                if (++shown>20) { error+="\n  ...and "+String(static_cast<int>(conflicts.size())-20)+" more"; break; }
                error+="\n  "+message;
            }
            return false;
        }
        if (items.size()>maximumEntries-2) { error="Too many packaged resources."; return false; }
        return true;
    }
};

struct RuntimeFiles {
    juce::File root;
    juce::var shaderCache;   // where the packaged shader binaries came from and what they are keyed to (metadata/shader-cache.json)
    std::vector<std::pair<String,juce::File>> contents;
};

bool FindRuntime(const juce::File& templateRoot,const Profile& p,bool client,RuntimeFiles& result,String& error)
{
    const auto role=client ? "client" : "server";
    result.root=templateRoot.getChildFile(role);
    const auto executable=client ? "DjehutiGamePlayer.exe" : "CreationEngineServer.exe";
    const auto add=[&](const String& key,bool required) {
        const auto file=result.root.getChildFile(key);
        if (file.existsAsFile()) { result.contents.emplace_back(key,file); return true; }
        if (required) error="Missing "+p.configuration+" runtime file "+String(role)+"/"+key+".";
        return !required;
    };
    if (!add(executable,true) || !add("runtime-template.json",true)) return false;
    const auto templateInfo=juce::JSON::parse(result.root.getChildFile("runtime-template.json").loadFileAsString());
    if (ReadString(templateInfo,"configuration")!=p.configuration || ReadString(templateInfo,"role")!=role ||
        ReadString(templateInfo,"architecture")!=p.architecture ||
        static_cast<int>(Get(templateInfo,"runtime"))!=runtimeCompatibility) {
        error="The "+String(role)+" runtime template does not match the requested configuration or package runtime.";
        return false;
    }
    const auto deps=Get(templateInfo,"dependencies");
    if (!deps.isArray() || deps.getArray()->size()>64) { error="Invalid runtime template dependencies."; return false; }
    for (const auto& row : *deps.getArray()) {
        const auto name=row.toString();
        if (!PortablePath(name) || name.containsChar('/') || !name.endsWithIgnoreCase(".dll") || !add(name,true)) return false;
    }
    for (const auto* name : {"EngineLifecycle.frust","CoreNodes.frust","CoreNodesLibrary.frust"})
        if (!add("plugins/"+String(name),true)) return false;
    if (client) {
        if (p.vr() && (!static_cast<bool>(Get(templateInfo,"openxr")) ||
                !result.root.getChildFile("openxr_loader.dll").existsAsFile())) {
            error="The client template lacks OpenXR support.";
            return false;
        }
        const auto shaders=result.root.getChildFile("shaders").findChildFiles(juce::File::findFiles,true);
        if (shaders.isEmpty()) { error="The client runtime shader directory is missing."; return false; }
        for (const auto& shader : shaders)
            if (shader.hasFileExtension("vert;frag;glsl") && !add(Normalize(shader.getRelativePathFrom(result.root)),true))
                return false;
        // Linked programs prepared at build time (Scene.shadersPrepare) travel with the client so a first start loads them
        // instead of linking. They are keyed by driver and sources, so another GPU simply misses and compiles; absence is fine.
        // The template's own cache wins; without one the programs prepared by this editor on this machine (the cache it keeps
        // beside its executable, filled by Scene.shadersPrepare or by ordinary use) are packaged, so no manual copy is needed.
        auto cache=result.root.getChildFile("shader-cache");
        auto source=String("template");
        if (cache.findChildFiles(juce::File::findFiles,false,"*.glbin").isEmpty()) {
            cache=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("shader-cache");
            source="editor";
        }
        auto info=Object();
        int packaged=0, empty=0;
        juce::int64 bytes=0;
        if (cache.isDirectory()) {
            for (const auto& entry : cache.findChildFiles(juce::File::findFiles,false,"*.glbin")) {
                if (entry.getSize()<=0) { ++empty; continue; }   // a damaged binary is left out: the runtime compiles that program
                const auto key="shader-cache/"+entry.getFileName();
                result.contents.emplace_back(key,entry);
                ++packaged; bytes+=entry.getSize();
            }
            const auto manifest=cache.getChildFile("manifest.json");
            if (manifest.existsAsFile()) {
                result.contents.emplace_back("shader-cache/manifest.json",manifest);
                const auto parsed=juce::JSON::parse(manifest.loadFileAsString());
                Put(info,"renderer",ReadString(parsed,"renderer")); Put(info,"glVersion",ReadString(parsed,"glVersion"));
            }
        }
        // Binaries are keyed to driver and shader sources: a different GPU or driver simply misses and the runtime links from
        // the portable sources shipped in shaders/. An empty or absent cache therefore costs start time, not function.
        Put(info,"source",source); Put(info,"binaries",packaged); Put(info,"bytes",bytes); Put(info,"damagedSkipped",empty);
        Put(info,"portableSources",static_cast<int>(shaders.size()));
        result.shaderCache=info;
    }
    if (!add("THIRD-PARTY-NOTICES.txt",true)) return false;
    for (const auto& file : result.root.getChildFile("licenses").findChildFiles(juce::File::findFiles,false))
        if (!add("licenses/"+file.getFileName(),true)) return false;
    return true;
}

bool WriteZip(const std::vector<std::pair<String,juce::File>>& items,const juce::File& destination,String& error)
{
    juce::ZipFile::Builder archive;
    for (const auto& [key,file] : items) archive.addFile(file,6,key);
    juce::FileOutputStream output(destination);
    if (output.openedOk() && archive.writeToStream(output,nullptr)) {
        output.flush();
        if (output.getStatus().wasOk()) return true;
    }
    error="Could not write "+destination.getFileName()+".";
    return false;
}
}

juce::File DefaultTemplateRoot(const Profile& p,String& error)
{
    const auto beside=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    const auto installed=beside.getChildFile("runtime-templates").getChildFile(p.configuration);
    if (installed.isDirectory()) return installed;
    const auto descriptor=juce::JSON::parse(beside.getChildFile("export-templates.json").loadFileAsString());
    const auto location=ReadString(descriptor,p.configuration.toRawUTF8());
    if (juce::File::isAbsolutePath(location)) return juce::File(location);
    error="No "+p.configuration+" runtime templates are installed. Build the distribution templates or choose a template directory.";
    return {};
}

bool ExportGame(const ExportRequest& r,bool validateOnly,juce::var& result,String& error,const Progress& report)
{
    const auto start=Clock::now();
    const auto progress=[&](const String& state) { if (report) report(state); };
    if (!Validate(r.profile,error)) return false;
    const gameplay::SpatialConfigStrings gameSpatial{ r.game.spatial.regionSize, r.game.spatial.streamRadius, r.game.spatial.neighborhood };
    const gameplay::SpatialConfigStrings profileSpatial{ r.profile.regionSize, r.profile.streamRadius, r.profile.neighborhood };
    const auto effectiveSpatial = gameplay::ResolveSpatialConfig(gameSpatial, &profileSpatial, nullptr);
    if (effectiveSpatial.regionSize.isNotEmpty()) {
        gameplay::SpatialSettings settings;
        if (!gameplay::ConfigureSpatialSettings(settings, effectiveSpatial.regionSize, effectiveSpatial.streamRadius, effectiveSpatial.neighborhood)) {
            error="Invalid export spatial streaming settings.";
            return false;
        }
    }
    const auto entry=r.profile.entryScene.isEmpty() ? r.game.entrySceneId : r.profile.entryScene;
    if (std::none_of(r.game.scenes.begin(),r.game.scenes.end(),[&](const auto& scene){return scene.id==entry;})) {
        error="The export profile refers to a missing entry scene.";
        return false;
    }
    if (!validateOnly && (r.output==juce::File{} || r.output.exists() || !r.output.getParentDirectory().createDirectory())) {
        error="Choose a new output directory. Existing distributions are preserved.";
        return false;
    }
    auto templateRoot=r.templateRoot;
    if (templateRoot==juce::File{}) templateRoot=DefaultTemplateRoot(r.profile,error);
    if (templateRoot==juce::File{}) return false;
    RuntimeFiles clientFiles, serverFiles;
    if ((r.profile.client() && !FindRuntime(templateRoot,r.profile,true,clientFiles,error)) ||
        (r.profile.server() && !FindRuntime(templateRoot,r.profile,false,serverFiles,error))) return false;

    progress("Validating assets and dependency references");
    Discovery discovery{r};
    discovery.prepareExclusions();
    if (!discovery.scan(error)) return false;
    auto& entries=discovery.items;
    auto game=r.game;
    game.catalogAssetId.clear();
    for (const auto& pair : discovery.packs) {
        const auto id=pair.upToFirstOccurrenceOf("/",false,false), version=pair.fromFirstOccurrenceOf("/",false,false);
        if (std::none_of(game.requiredPacks.begin(),game.requiredPacks.end(),[&](const auto& p) {
            return p.packId==id && p.version==version;
        })) game.requiredPacks.add({id,version});
    }
    entries.emplace("metadata/game.xml",[&game](auto& data){data=project::EngineGameDocumentStore::encodeGame(game); return true;});
    if (r.profile.client()) {
        auto info=clientFiles.shaderCache;
        entries.emplace("metadata/shader-cache.json",[info](auto& data){data=Bytes(juce::JSON::toString(info,false)); return true;});
    }
    entries.emplace("metadata/export-manifest.json",[&discovery](auto& data){
        // Reproducible: ordered by resource key, no times, no machine paths. Says why each resource is in the package.
        juce::Array<juce::var> rows;
        for (const auto& [key,why] : discovery.origins) {
            auto row=Object();
            Put(row,"path",key); Put(row,"origin",why);
            for (const auto& descriptor : discovery.catalog.assets)
                if (key=="project/"+descriptor.logicalPath) { Put(row,"asset",descriptor.versionId.isEmpty() ? descriptor.id : descriptor.versionId); break; }
            rows.add(row);
        }
        juce::Array<juce::var> skipped;
        for (const auto& [key,rule] : discovery.excluded) {
            auto row=Object();
            Put(row,"path",key); Put(row,"rule",rule);
            skipped.add(row);
        }
        auto document=Object();
        Put(document,"format",1); Put(document,"resources",rows); Put(document,"excluded",skipped);
        data=Bytes(juce::JSON::toString(document,false));
        return true;
    });
    entries.emplace("metadata/catalog.json",[&](auto& data){data=Bytes(juce::JSON::toString(creation::assets::toVar(discovery.catalog),true)); return true;});
    const auto parent=validateOnly ? juce::File{} : r.output.getParentDirectory();
    const auto stage=validateOnly ? juce::File{} : parent.getNonexistentChildFile(".djehuti-export-"+juce::Uuid().toString(),"",false);
    if (!validateOnly && !stage.createDirectory()) { error="Could not create an export staging directory."; return false; }
    struct RemoveStage {
        juce::File dir;
        ~RemoveStage() { if (dir!=juce::File{} && dir.getFileName().startsWith(".djehuti-export-")) (void)dir.deleteRecursively(); }
    } cleanup{stage};
    const auto scratch=validateOnly ? juce::File{} : stage.getChildFile("work");
    if (!validateOnly && !scratch.createDirectory()) { error="Could not create package workspace."; return false; }
    std::vector<std::pair<String,juce::File>> archived;
    juce::Array<juce::var> inventory;
    juce::String canonical;
    juce::int64 rawBytes{};
    std::set<String> insensitive;
    for (const auto& [key,read] : entries) {
        if (!insensitive.insert(key.toLowerCase()).second) {
            error="Two resource keys collide on Windows: "+key+".";
            return false;
        }
        MemoryBlock data;
        if (!read(data)) { error="Could not read export resource "+key+"."; return false; }
        const auto size=static_cast<juce::int64>(data.getSize());
        if (size>maximumEntry || rawBytes+size>maximumContent) { error="The package exceeds the resource size limit."; return false; }
        rawBytes+=size;
        auto record=Object();
        const auto hash=Hash(data);
        Put(record,"path",key); Put(record,"bytes",size); Put(record,"sha256",hash);
        inventory.add(record);
        canonical+=key+"\n"+hash+"\n";
        if (validateOnly) continue;
        const auto spool=scratch.getChildFile(juce::String(inventory.size())+".dat");
        juce::FileOutputStream target(spool);
        if (!target.openedOk() || !target.write(data.getData(),data.getSize())) {
            error="Could not prepare export resource "+key+".";
            return false;
        }
        archived.emplace_back(key,spool);
    }
    result=Object();
    const auto content=Hash(Bytes(canonical));
    Put(result,"contentId",content); Put(result,"resources",inventory); Put(result,"resourceBytes",rawBytes);
    if (r.profile.client()) Put(result,"shaderCache",clientFiles.shaderCache);
    Put(result,"validationOnly",validateOnly);
    if (validateOnly) return true;
    progress("Writing immutable game content");
    const auto zip=scratch.getChildFile(contentName);
    if (!WriteZip(archived,zip,error)) return false;
    const auto archiveHash=HashFile(zip);
    juce::int64 dependencyBytes{}, packageBytes{};
    const auto distribute=[&](const String& role,const RuntimeFiles& runtime) {
        const auto target=stage.getChildFile(role);
        if (!target.createDirectory()) { error="Could not create the "+role+" distribution."; return false; }
        if (!zip.copyFileTo(target.getChildFile(contentName))) { error="Could not install packaged game content."; return false; }
        juce::Array<juce::var> files;
        for (const auto& [key,from] : runtime.contents) {
            const auto to=target.getChildFile(key);
            if (!to.getParentDirectory().createDirectory() || !from.copyFileTo(to)) {
                error="Could not copy runtime dependency "+key+"."; return false;
            }
            dependencyBytes+=to.getSize();
            auto value=Object();
            Put(value,"path",key); Put(value,"sha256",HashFile(to));
            files.add(value);
        }
        auto manifest=Object();
        Put(manifest,"format",packageFormat); Put(manifest,"runtime",runtimeCompatibility);
        Put(manifest,"protocol",gameplay::protocolVersion); Put(manifest,"role",role);
        Put(manifest,"profile",ToJson(r.profile)); Put(manifest,"contentId",content); Put(manifest,"archiveSha256",archiveHash);
        juce::Array<juce::var> required{"windows-x64","msvc-x64",r.profile.provider};
        if (role=="client") required.add("opengl");
        if (role=="client" && r.profile.vr()) required.add("openxr-for-vr");
        Put(manifest,"capabilities",required);
        Put(manifest,"resources",inventory); Put(manifest,"runtimeFiles",files);
        if (!target.getChildFile(manifestName).replaceWithText(juce::JSON::toString(manifest,false))) {
            error="Could not write the package manifest."; return false;
        }
        const auto launch=role=="client" ? String("Run DjehutiGamePlayer.exe.") :
            String("Run CreationEngineServer.exe --world world --gameplay-port 27640 --credentials PATH.\n"
                   "Keep the default loopback bind or explicitly select a trusted interface. "
                   "Use an encrypted tunnel across untrusted networks.");
        const auto guide=launch+"\n\nKeep installation files read-only and use --data-dir for a separate writable location.\n"
            "Windows x64, Microsoft VC++ runtime and the appropriate GPU/OpenXR runtime are system prerequisites.\n";
        if (!target.getChildFile("LAUNCH.txt").replaceWithText(guide)) { error="Could not write launch instructions."; return false; }
        if (!Package::Open(target,error)) return false;
        // Ship the scripts compiled, so a first start does not have to (Runtime/ScriptPrecompile.h).
        progress("Compiling the game's scripts for the "+role+" distribution");
        if (!runtime::RunScriptCompiler({"--package",target.getFullPathName(),
                "--cache-dir",target.getChildFile("script-cache").getFullPathName()}))
            progress("No optimised script compiler; the "+role+" will compile its scripts on first start");
        for (const auto& file : target.findChildFiles(juce::File::findFiles,true)) packageBytes+=file.getSize();
        return true;
    };
    progress("Staging standalone executables and validating their manifests");
    if ((r.profile.client() && !distribute("client",clientFiles)) ||
        (r.profile.server() && !distribute("server",serverFiles))) return false;
    if (!scratch.deleteRecursively()) { error="Could not remove the export workspace."; return false; }
    if (r.profile.archive) {
        progress("Creating the downloadable distribution archive");
        std::vector<std::pair<String,juce::File>> files;
        for (const auto& file : stage.findChildFiles(juce::File::findFiles,true))
            files.emplace_back(Normalize(file.getRelativePathFrom(stage)),file);
        const auto archive=stage.getChildFile("distribution.zip");
        if (!WriteZip(files,archive,error)) return false;
        Put(result,"archiveBytes",archive.getSize());
    }
    if (r.output.exists() || !stage.moveFileTo(r.output)) { error="Could not publish the complete distribution."; return false; }
    cleanup.dir=juce::File{};
    Put(result,"output",r.output.getFullPathName()); Put(result,"packageBytes",packageBytes);
    Put(result,"runtimeBytes",dependencyBytes);
    Put(result,"elapsedMs",static_cast<juce::int64>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count()));
    return true;
}
}
