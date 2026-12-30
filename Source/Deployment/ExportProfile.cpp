#include "ExportProfile.h"
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <bcrypt.h>
 #pragma comment(lib, "bcrypt.lib")
#endif
#include <vector>
#include <juce_cryptography/juce_cryptography.h>
#include <set>

namespace ce::deployment
{
namespace
{
juce::String ProfilePath(const project::GameDocumentInfo& game)
{
    return "engine/games/"+game.id+"/export-profiles.json";
}
}

juce::var Get(const juce::var& v,const char* key) { return v.getProperty(key,{}); }
juce::var Object() { return new juce::DynamicObject; }
void Put(juce::var& v,const char* key,juce::var value) { v.getDynamicObject()->setProperty(key,std::move(value)); }
juce::String ReadString(const juce::var& v,const char* key,juce::String fallback)
{
    const auto value=Get(v,key);
    return value.isVoid() ? fallback : value.toString();
}
bool Token(const juce::String& value,int limit)
{
    return value.isNotEmpty() && value.length()<=limit && value!="." && value!=".." &&
        value.containsOnly("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-");
}
bool PortablePath(const juce::String& value)
{
    if (value.isEmpty() || value.length()>400 || value.startsWithChar('/') || value.endsWithChar('/') ||
        value.contains("//") || value.containsAnyOf("\\:*?\"<>|\r\n\t")) return false;
    static const juce::StringArray reserved{"con","prn","aux","nul","com1","com2","com3","com4","com5","com6","com7","com8","com9",
        "lpt1","lpt2","lpt3","lpt4","lpt5","lpt6","lpt7","lpt8","lpt9"};
    const auto parts=juce::StringArray::fromTokens(value,"/","");
    for (const auto& part : parts) {
        if (part.isEmpty() || part.startsWithChar('.') || part.endsWithChar('.') || part.trim()!=part ||
            reserved.contains(part.upToFirstOccurrenceOf(".",false,false).toLowerCase())) return false;
        for (auto code : part) if (code<32) return false;
    }
    return true;
}
bool Digest(const juce::String& v) { return v.length()==64 && v.containsOnly("0123456789abcdef"); }
namespace {
// SHA-256 through Windows CNG. A package is over a gigabyte and every start verifies it; juce::SHA256 compiled in a
// Debug build took 40 s for that, and the system's implementation is optimised whatever this program's build is.
class Sha256 {
public:
    Sha256() {
        if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) < 0) hash = nullptr;
    }
    ~Sha256() { if (hash) BCryptDestroyHash(hash); }
    bool add(const void* data, size_t size) {
        return hash && BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0) >= 0;
    }
    juce::String hex() {
        unsigned char digest[32];
        if (!hash || BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) return {};
        return juce::String::toHexString(digest, sizeof(digest), 0);
    }
private:
    BCRYPT_HASH_HANDLE hash{};
};
}
juce::String Hash(const juce::MemoryBlock& bytes)
{
    Sha256 sha;
    return bytes.getSize() == 0 || sha.add(bytes.getData(), bytes.getSize()) ? sha.hex() : juce::String{};
}
juce::String HashFile(const juce::File& path)
{
    juce::FileInputStream stream(path);
    if (!stream.openedOk()) return {};
    Sha256 sha;
    std::vector<char> block(1024 * 1024);
    for (;;) {
        const auto count = stream.read(block.data(), static_cast<int>(block.size()));
        if (count <= 0) break;
        if (!sha.add(block.data(), static_cast<size_t>(count))) return {};
    }
    return stream.getStatus().wasOk() ? sha.hex() : juce::String{};
}

bool Validate(const Profile& p,juce::String& error)
{
    const auto fail=[&](const char* message) { error=message; return false; };
    if (!Token(p.id) || !Token(p.applicationId) || !Token(p.version,48) || !Token(p.world,64))
        return fail("Profile ID, application ID, version and world must use portable identifiers.");
    if (p.title.trim().isEmpty() || p.title.length()>120 || p.publisher.trim().isEmpty() || p.publisher.length()>120)
        return fail("The export requires a title and publisher of at most 120 characters.");
    if (!juce::StringArray{"desktop","vr","desktop-vr","server","combined"}.contains(p.target))
        return fail("Unknown export target.");
    if (p.architecture!="x64" || (p.configuration!="Debug" && p.configuration!="Release"))
        return fail("Select Windows x64 with a Debug or Release runtime.");
#if !(JUCE_DEBUG || defined(CE_DEVELOPMENT_RUNTIME))
    // Only a development runtime (Debug, or a build with CREATION_ENGINE_DEVELOPMENT_RUNTIME) can honour diagnostics, so a shipped
    // Release runtime refuses a package that asks for them.
    if (p.diagnostics && p.configuration=="Release") return fail("Developer diagnostics require a Debug export.");
#endif
    if (!juce::StringArray{"memory","sqlite","rocksdb"}.contains(p.provider)) return fail("Unknown persistence provider.");
    if (!juce::StringArray{"quiet","info","debug"}.contains(p.logging)) return fail("Unknown logging level.");
    if (p.port.isEmpty() || !p.port.containsOnly("0123456789") || p.port.getLargeIntValue()<1 || p.port.getLargeIntValue()>65535)
        return fail("The default multiplayer port must be 1 through 65535.");
    for (const auto& path : {p.icon,p.startup})
        if (path.isNotEmpty() && !PortablePath(path)) return fail("Startup UI and icon must use game-relative VFS paths.");
    if (p.entryScene.isNotEmpty() && !Token(p.entryScene)) return fail("An entry scene must use its authored scene ID.");
    if (p.include.size()>512) return fail("An export supports up to 512 explicit include rules.");
    if (p.exclude.size()>512) return fail("An export supports up to 512 exclude rules.");
    for (const auto* list : {&p.include,&p.exclude})
    for (auto path : *list) {
        const auto what=list==&p.include ? "explicit include" : "exclude";
        if (path.startsWith("asset:")) {
            // `asset:<id>` or `asset:<id>@<version>`, one prefix only (catalog ids that carry "asset:" are not prefixed again).
            const auto id=path.substring(6);
            const auto version=id.fromFirstOccurrenceOf("@",false,false);
            if (!Token(id.upToFirstOccurrenceOf("@",false,false),96) || (id.containsChar('@') && !(version.isNotEmpty() && version.containsOnly("0123456789"))))
                return fail((juce::String("An ")+what+" asset rule has an invalid catalog ID.").toRawUTF8());
        } else if (!PortablePath(path.endsWithChar('/') ? path.dropLastCharacters(1) : path))
            return fail((juce::String("An ")+what+" rule has an invalid VFS path.").toRawUTF8());
    }
    return true;
}

juce::var ToJson(const Profile& p)
{
    auto result=Object();
    Put(result,"id",p.id); Put(result,"title",p.title); Put(result,"applicationId",p.applicationId);
    Put(result,"publisher",p.publisher); Put(result,"version",p.version); Put(result,"target",p.target);
    Put(result,"architecture",p.architecture); Put(result,"configuration",p.configuration);
    Put(result,"icon",p.icon); Put(result,"startup",p.startup); Put(result,"entryScene",p.entryScene);
    Put(result,"provider",p.provider); Put(result,"regionSize",p.regionSize); Put(result,"streamRadius",p.streamRadius);
    Put(result,"neighborhood",p.neighborhood); Put(result,"world",p.world); Put(result,"port",p.port);
    Put(result,"logging",p.logging); Put(result,"archive",p.archive); Put(result,"diagnostics",p.diagnostics);
    juce::Array<juce::var> values;
    for (const auto& path : p.include) values.add(path);
    Put(result,"include",values);
    juce::Array<juce::var> excluded;
    for (const auto& path : p.exclude) excluded.add(path);
    Put(result,"exclude",excluded);
    return result;
}
bool FromJson(const juce::var& v,Profile& p,juce::String& error)
{
    if (!v.isObject()) { error="The export profile must be a JSON object."; return false; }
    Profile result;
    for (const auto& [key,value] : std::initializer_list<std::pair<const char*,juce::String*>>{
        {"id",&result.id},{"title",&result.title},{"applicationId",&result.applicationId},{"publisher",&result.publisher},
        {"version",&result.version},{"target",&result.target},{"architecture",&result.architecture},{"configuration",&result.configuration},
        {"icon",&result.icon},{"startup",&result.startup},{"entryScene",&result.entryScene},{"provider",&result.provider},
        {"regionSize",&result.regionSize},{"streamRadius",&result.streamRadius},{"neighborhood",&result.neighborhood},
        {"world",&result.world},{"port",&result.port},{"logging",&result.logging}}) {
        const auto entry=Get(v,key);
        if (entry.isVoid()) continue;
        if (!entry.isString()) { error="Invalid export profile property "+juce::String(key)+"."; return false; }
        *value=entry.toString();
    }
    for (const auto& [key,value] : std::initializer_list<std::pair<const char*,bool*>>{{"archive",&result.archive},{"diagnostics",&result.diagnostics}}) {
        const auto entry=Get(v,key);
        if (entry.isVoid()) continue;
        if (!entry.isBool()) { error="Invalid export profile property "+juce::String(key)+"."; return false; }
        *value=static_cast<bool>(entry);
    }
    const auto rules=Get(v,"include");
    if (!rules.isVoid()) {
        if (!rules.isArray()) { error="Export include rules must be an array."; return false; }
        for (const auto& rule : *rules.getArray()) {
            if (!rule.isString()) { error="Export include rules must be strings."; return false; }
            result.include.add(rule.toString());
        }
    }
    const auto excludeRules=Get(v,"exclude");
    if (!excludeRules.isVoid()) {
        if (!excludeRules.isArray()) { error="Export exclude rules must be an array."; return false; }
        for (const auto& rule : *excludeRules.getArray()) {
            if (!rule.isString()) { error="Export exclude rules must be strings."; return false; }
            result.exclude.add(rule.toString());
        }
    }
    if (!Validate(result,error)) return false;
    p=std::move(result);
    return true;
}
Profile DefaultProfile(const project::GameDocumentInfo& game)
{
    Profile p;
    p.applicationId="game."+game.id;
    p.title=game.name;
    p.publisher="Independent developer";
    if (game.spatial.regionSize.isNotEmpty()) {
        p.regionSize = game.spatial.regionSize;
        if (game.spatial.streamRadius.isNotEmpty()) p.streamRadius = game.spatial.streamRadius;
        if (game.spatial.neighborhood.isNotEmpty()) p.neighborhood = game.spatial.neighborhood;
    }
    return p;
}
bool LoadProfiles(const creation::assets::ProjectSession& session,const project::GameDocumentInfo& game,
                  std::vector<Profile>& profiles,juce::String& error)
{
    profiles.clear();
    juce::MemoryBlock bytes;
    bool found{};
    if (!session.readOptionalEntry(ProfilePath(game),bytes,found,error)) return false;
    if (!found) return true;
    const auto value=juce::JSON::parse(bytes.toString());
    if (!value.isArray() || value.getArray()->size()>64) { error="The stored export profiles are invalid."; return false; }
    std::set<juce::String> ids;
    for (const auto& row : *value.getArray()) {
        Profile p;
        if (!FromJson(row,p,error)) return false;
        if (!ids.insert(p.id.toLowerCase()).second) { error="Duplicate export profile ID."; return false; }
        profiles.push_back(std::move(p));
    }
    return true;
}
bool SaveProfiles(creation::assets::ProjectSession& session,const project::GameDocumentInfo& game,
                  const std::vector<Profile>& profiles,juce::String& error)
{
    juce::Array<juce::var> rows;
    std::set<juce::String> ids;
    for (const auto& p : profiles) {
        if (!Validate(p,error)) return false;
        if (!ids.insert(p.id.toLowerCase()).second) { error="Duplicate export profile ID."; return false; }
        rows.add(ToJson(p));
    }
    const auto content=juce::JSON::toString(juce::var(rows),false);
    if (session.writeEntry(ProfilePath(game),juce::MemoryBlock(content.toRawUTF8(),content.getNumBytesAsUTF8()))) return true;
    error=session.getLastWriteError();
    return false;
}
}
