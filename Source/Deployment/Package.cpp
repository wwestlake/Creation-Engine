#include "Package.h"
#include "Gameplay/GameplayProtocol.h"
#include "Content/ContentLayers.h"
#include <map>
#include <mutex>
#include <set>

namespace ce::deployment
{
namespace
{
constexpr auto maxEntry=juce::int64{512}*1024*1024;
constexpr int maxEntries=20000;
struct Descriptor { int index{}; juce::int64 bytes{}; juce::String digest; };
struct Archive {
    explicit Archive(const juce::File& file) : zip(file) {}
    juce::ZipFile zip;
    std::map<juce::String,Descriptor> files;
    std::mutex mutex;

    bool read(const juce::String& path,juce::MemoryBlock& result)
    {
        const auto declared=files.find(path);
        if (declared==files.end()) return false;
        std::lock_guard lock(mutex);
        std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(declared->second.index));
        if (!input) return false;
        result.reset();
        const auto bytes=static_cast<size_t>(declared->second.bytes);
        input->readIntoMemoryBlock(result,static_cast<juce::int64>(bytes+1));
        return result.getSize()==bytes && Hash(result)==declared->second.digest;
    }
};
bool ReadJson(const juce::File& file,juce::var& value)
{
    return file.getSize()>0 && file.getSize()<=16*1024*1024 &&
        juce::JSON::parse(file.loadFileAsString(),value).wasOk() && value.isObject();
}
}

std::shared_ptr<const Package> Package::Open(const juce::File& directory,juce::String& error)
{
    const auto fail=[&](const juce::String& message)->std::shared_ptr<const Package> { error=message; return {}; };
    juce::var manifest;
    if (!ReadJson(directory.getChildFile(manifestName),manifest)) return fail("Missing or invalid game-package.json.");
    if (static_cast<int>(Get(manifest,"format"))!=packageFormat ||
        static_cast<int>(Get(manifest,"runtime"))!=runtimeCompatibility ||
        static_cast<int>(Get(manifest,"protocol"))!=gameplay::protocolVersion)
        return fail("The game package requires a different Engine runtime or network protocol.");
    auto result=std::make_shared<Package>();
    result->directory=directory;
    if (!FromJson(Get(manifest,"profile"),result->profile,error)) return {};
    result->role=ReadString(manifest,"role");
    if (result->role!="client" && result->role!="server") return fail("Invalid package role.");
    result->contentId=ReadString(manifest,"contentId");
    result->content=result->contentId;
    const auto archiveHash=ReadString(manifest,"archiveSha256");
    const auto file=directory.getChildFile(contentName);
    if (!Digest(result->contentId) || !Digest(archiveHash) || HashFile(file)!=archiveHash)
        return fail("Missing or corrupt game-content.zip. Reinstall this game version.");

    const auto dependencies=Get(manifest,"runtimeFiles");
    if (!dependencies.isArray() || dependencies.getArray()->size()>256) return fail("Invalid runtime dependency manifest.");
    for (const auto& row : *dependencies.getArray()) {
        const auto path=ReadString(row,"path"), digest=ReadString(row,"sha256");
        if (!PortablePath(path) || !Digest(digest) || HashFile(directory.getChildFile(path))!=digest)
            return fail("Missing or corrupt runtime dependency "+path+".");
    }

    auto archive=std::make_shared<Archive>(file);
    const auto entries=Get(manifest,"resources");
    if (!entries.isArray() || entries.getArray()->size()>maxEntries ||
        entries.getArray()->size()!=archive->zip.getNumEntries()) return fail("The packaged resource directory is invalid.");
    std::map<juce::String,int> names;
    std::set<juce::String> insensitive;
    for (int index=0;index<archive->zip.getNumEntries();++index) {
        const auto* entry=archive->zip.getEntry(index);
        if (!entry || !PortablePath(entry->filename) || !names.emplace(entry->filename,index).second ||
            !insensitive.insert(entry->filename.toLowerCase()).second)
            return fail("Unsafe or duplicate game resource path.");
    }
    juce::String canonical;
    for (const auto& row : *entries.getArray()) {
        const auto path=ReadString(row,"path"), digest=ReadString(row,"sha256");
        const auto bytes=Get(row,"bytes");
        const auto count=static_cast<juce::int64>(bytes);
        const auto found=names.find(path);
        if (found==names.end() || !Digest(digest) || (!bytes.isInt() && !bytes.isInt64()) || count<0 || count>maxEntry ||
            archive->zip.getEntry(found->second)->uncompressedSize!=count ||
            !archive->files.emplace(path,Descriptor{found->second,count,digest}).second)
            return fail("Invalid packaged resource entry "+path+".");
        canonical+=path+"\n"+digest+"\n";
    }
    if (Hash(juce::MemoryBlock(canonical.toRawUTF8(),canonical.getNumBytesAsUTF8()))!=result->contentId)
        return fail("The package content identity does not match its resource directory.");

    juce::MemoryBlock catalogData, gameData;
    auto catalog=std::make_shared<creation::assets::AssetCatalog>();
    if (!archive->read("metadata/catalog.json",catalogData) ||
        !creation::assets::fromVar(juce::JSON::parse(catalogData.toString()),*catalog) ||
        !archive->read("metadata/game.xml",gameData) ||
        !project::EngineGameDocumentStore::decodeGame(gameData,result->game,error))
        return fail(error.isEmpty() ? "Invalid packaged game document or catalog." : error);

    result->resources={
        std::move(catalog),
        [archive](const auto& path,auto& data){return PortablePath(path) && archive->read("project/"+path,data);},
        [archive] {
            juce::StringArray paths;
            for (const auto& [path,entry] : archive->files) {
                (void)entry;
                if (path.startsWith("project/")) paths.add(path.substring(8));
            }
            return paths;
        },
        [archive](const auto& id,const auto& version,const auto& path,auto& data) {
            return Token(id) && Token(version) && PortablePath(path) && archive->read("packs/"+id+"/"+version+"/"+path,data);
        },
        [archive](const auto& id,const auto& version) {
            juce::StringArray entries;
            const auto prefix="packs/"+id+"/"+version+"/";
            for (const auto& [key,entry] : archive->files) {
                (void)entry;
                if (key.startsWith(prefix)) entries.add(key.substring(prefix.length()));
            }
            return entries;
        }
    };
    if (!result->entry()) return fail("The exported entry scene is absent.");
    return result;
}

const project::SceneDocumentInfo* Package::entry() const
{
    const auto id=profile.entryScene.isEmpty() ? game.entrySceneId : profile.entryScene;
    for (const auto& s : game.scenes) if (s.id==id) return &s;
    return nullptr;
}

juce::String Option(const juce::ArgumentList& args,const char* key)
{
    const auto i=args.indexOfOption(key);
    return i>=0 && i+1<args.size() ? args[i+1].text : juce::String{};
}

std::shared_ptr<const Package> WithLayers(std::shared_ptr<const Package> package,const juce::File& data,const juce::String& option,
                                          juce::String& error,const juce::Array<juce::File>& extraRoots)
{
    if (!package) return {};
    juce::Array<juce::File> roots{package->directory.getChildFile("layers")};
    if (data!=juce::File{}) roots.add(data.getChildFile("layers"));
    roots.addArray(extraRoots);
    const auto stack=content::InstalledStack(package->resources,package->contentId,roots,option);
    juce::Logger::writeToLog(stack.Summary());
    if (!stack.ok()) { error=stack.Error(); return {}; }
    auto layered=std::make_shared<Package>(*package);
    layered->resources=stack.resources;
    layered->content=stack.content;
    layered->layers=stack.identities;
    layered->layerReport=stack.Report();
    layered->layerSummary=stack.Summary();
    return layered;
}

juce::File ResolveDataDirectory(const Package& package,const juce::String& overridePath,juce::String& error)
{
    const auto directory=overridePath.isEmpty()
        ? juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile(package.profile.applicationId)
        : juce::File::getCurrentWorkingDirectory().getChildFile(overridePath);
    if (directory==package.directory || directory.isAChildOf(package.directory)) {
        error="Choose a writable data directory outside the installation.";
        return {};
    }
    const auto created=directory.createDirectory();
    if (created.failed()) { error=created.getErrorMessage(); return {}; }
    return directory;
}

bool CheckWorldVersion(const Package& p,const juce::File& store,const juce::String& name,juce::String& error)
{
    if (!Token(name,64) || store==p.directory || store.isAChildOf(p.directory) || !store.createDirectory()) {
        error="The packaged world's writable store or world name is invalid.";
        return false;
    }
    const auto marker=store.getChildFile(name+".game.json");
    if (marker.exists()) {
        juce::var data;
        if (ReadJson(marker,data) && static_cast<int>(Get(data,"schema"))==1 &&
            ReadString(data,"application")==p.profile.applicationId && ReadString(data,"content")==p.contentId) return true;
        error="This world belongs to a different game or content version. Use the original export or a new world.";
        return false;
    }
    auto data=Object();
    Put(data,"schema",1); Put(data,"application",p.profile.applicationId); Put(data,"content",p.contentId);
    if (marker.replaceWithText(juce::JSON::toString(data,true))) return true;
    error="Could not write the game's world compatibility marker.";
    return false;
}

bool Materialize(const assets::GameResources& resources,const juce::String& root,const juce::File& destination,juce::String& error)
{
    if (!resources || !resources.entries || !destination.createDirectory()) {
        error="The resource decoder cache is unavailable.";
        return false;
    }
    for (const auto& key : resources.entries()) {
        if (!key.startsWith(root)) continue;
        const auto relative=key.substring(root.length());
        juce::MemoryBlock bytes;
        if (!PortablePath(relative) || !resources.read(key,bytes)) { error="Could not read "+key+"."; return false; }
        const auto file=destination.getChildFile(relative);
        if (!file.getParentDirectory().createDirectory() || !file.replaceWithData(bytes.getData(),bytes.getSize())) {
            error="Could not prepare decoder input "+relative+".";
            return false;
        }
    }
    return true;
}
}
