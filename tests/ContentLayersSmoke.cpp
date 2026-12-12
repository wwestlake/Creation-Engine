// Content layers (Source/Content/ContentLayers.h, docs/CONTENT_LAYERS.md): composition, load order, conflict reporting, refusal
// of broken stacks, installed folder layers, and the connect-time compatibility check that names a mismatched layer.
#include "Content/ContentLayers.h"
#include "Gameplay/GameplayProtocol.h"

#include <iostream>
#include <map>

namespace
{
int failures = 0;
void Check(bool ok, const char* what)
{
    if (!ok) { ++failures; std::cerr << "FAIL: " << what << std::endl; }
}

struct Memory {
    std::map<juce::String, juce::String> files;
    ce::assets::GameResources Resources()
    {
        auto self = this;
        auto catalog = std::make_shared<creation::assets::AssetCatalog>();
        creation::assets::AssetDescriptor rock;
        rock.id = "asset:rock"; rock.displayName = "Rock"; rock.logicalPath = "engine/games/g/assets/rock.glb";
        catalog->assets.add(rock);
        return {catalog,
            [self](const juce::String& path, juce::MemoryBlock& data) {
                const auto found = self->files.find(path);
                if (found == self->files.end()) return false;
                data.reset(); data.append(found->second.toRawUTF8(), found->second.getNumBytesAsUTF8());
                return true;
            },
            [self] { juce::StringArray out; for (const auto& [path, text] : self->files) out.add(path); return out; },
            {}, {}};
    }
};

juce::String Read(const ce::assets::GameResources& resources, const juce::String& path)
{
    juce::MemoryBlock data;
    return resources.read(path, data) ? data.toString() : juce::String("<missing>");
}

juce::String Manifest(const juce::String& id, const juce::String& version, const juce::String& needs = {})
{
    return "{\"format\":1,\"id\":\"" + id + "\",\"name\":\"" + id + "\",\"version\":\"" + version + "\",\"kind\":\"mod\"" +
           (needs.isEmpty() ? juce::String{} : ",\"requires\":[\"" + needs + "\"]") + "}";
}
} // namespace

int main()
{
    ce::project::GameDocumentInfo game;
    game.id = "g";
    const juce::String root = "engine/games/g/layers/";
    const juce::String code = "engine/games/g/code/plugins/rules.frust";
    const juce::String scene = "engine/games/g/scenes/entry.xml";

    Memory project;
    project.files[code] = "base rules";
    project.files[scene] = "base scene";
    project.files["engine/games/g/assets/rock.glb"] = "rock";
    project.files[root + "a/layer.json"] = Manifest("a", "1.0");
    project.files[root + "a/files/" + code] = "rules from a";
    project.files[root + "a/files/engine/games/g/code/plugins/extra.frust"] = "added by a";
    project.files[root + "b/layer.json"] = Manifest("b", "2.0", "a");
    project.files[root + "b/files/" + code] = "rules from b";
    project.files[root + "b/files/" + scene] = "scene from b";
    project.files[root + "bad/layer.json"] = "{\"format\":1,\"id\":\"wrong\",\"version\":\"1\"}";
    const auto base = project.Resources();

    // No load order: the base game only, unchanged identity.
    {
        const auto stack = ce::content::ProjectStack(base, game);
        Check(stack.ok() && stack.enabled.isEmpty(), "no load order runs the base");
        Check(Read(stack.resources, code) == "base rules", "base read without layers");
        Check(stack.available.size() == 3, "three layers found");
        Check(stack.content.isEmpty(), "base identity unchanged");
    }
    // a then b: b wins the shared path (reported as a conflict), a's addition is visible, the base is untouched.
    juce::String contentAB;
    juce::StringArray identitiesAB;
    {
        const auto stack = ce::content::Compose(base, ce::content::ProjectLayers(base, game), {"a", "b"}, {}, "test");
        Check(stack.ok(), "a,b composes");
        Check(Read(stack.resources, code) == "rules from b", "last layer wins");
        Check(Read(stack.resources, scene) == "scene from b", "scene replaced");
        Check(Read(stack.resources, "engine/games/g/code/plugins/extra.frust") == "added by a", "addition visible");
        Check(stack.resources.entries().contains("engine/games/g/code/plugins/extra.frust"), "addition listed");
        Check(Read(base, code) == "base rules", "base file never changed");
        Check(stack.conflicts.size() == 1 && stack.conflicts[0].path == code && stack.conflicts[0].winner == "b" &&
              stack.conflicts[0].overridden == juce::StringArray{"a"}, "conflict reported with winner");
        Check(stack.overridden.size() == 2 && stack.added.size() == 1, "replaced and added counts");
        Check(stack.content.isNotEmpty() && stack.identities.size() == 2, "layered identity");
        Check(stack.resources.catalog && stack.resources.catalog->findById("asset:rock") != nullptr, "base catalog kept");
        contentAB = stack.content;
        identitiesAB = stack.identities;
        std::cout << stack.Summary() << std::endl;
    }
    // b then a: same layers, other order, other winner, other identity.
    {
        const auto stack = ce::content::Compose(base, ce::content::ProjectLayers(base, game), {"b", "a"}, {}, "test");
        Check(!stack.ok() && stack.Error().contains("requires a"), "requirement must load first");
        Check(!stack.resources, "refused stack has no resources");
    }
    {
        const auto stack = ce::content::Compose(base, ce::content::ProjectLayers(base, game), {"a"}, {}, "test");
        Check(stack.ok() && Read(stack.resources, code) == "rules from a" && stack.conflicts.empty(), "a alone, no conflict");
        Check(stack.content != contentAB, "different combination, different identity");
    }
    {
        const auto stack = ce::content::Compose(base, ce::content::ProjectLayers(base, game), {"a", "missing"}, {}, "test");
        Check(!stack.ok() && stack.Error().contains("missing"), "unknown layer refused");
        const auto broken = ce::content::Compose(base, ce::content::ProjectLayers(base, game), {"bad"}, {}, "test");
        Check(!broken.ok() && broken.Error().contains("folder name"), "invalid manifest refused");
    }
    // A saved load order in the project, and the per-run override.
    {
        auto withOrder = project;
        const auto order = ce::content::EncodeLoadOrder({"a"});
        withOrder.files[root + ce::content::loadOrderName] = order.toString();
        const auto layeredBase = withOrder.Resources();
        const auto saved = ce::content::ProjectStack(layeredBase, game);
        Check(saved.ok() && saved.enabled == juce::StringArray{"a"} && Read(saved.resources, code) == "rules from a", "saved order");
        const auto none = ce::content::ProjectStack(layeredBase, game, "none");
        Check(none.ok() && none.enabled.isEmpty() && Read(none.resources, code) == "base rules", "--layers none");
        const auto both = ce::content::ProjectStack(layeredBase, game, "a,b");
        Check(both.ok() && Read(both.resources, code) == "rules from b", "--layers a,b");
    }
    // A layer may not replace another layer.
    {
        auto sneaky = project;
        sneaky.files[root + "c/layer.json"] = Manifest("c", "1");
        sneaky.files[root + "c/files/engine/games/g/layers/a/layer.json"] = "x";
        const auto b2 = sneaky.Resources();
        const auto stack = ce::content::Compose(b2, ce::content::ProjectLayers(b2, game), {"c"}, {}, "test");
        Check(!stack.ok() && stack.Error().contains("unsafe"), "layer cannot replace a layer");
    }
    // Installed layers in folders: integrity is checked on read.
    {
        const auto temp = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory()
                              .getChildFile("content-layers-smoke");
        temp.deleteRecursively();
        const auto install = temp.getChildFile("install"), data = temp.getChildFile("data");
        install.getChildFile("patch1/files/" + code).create();
        install.getChildFile("patch1/layer.json").replaceWithText(Manifest("patch1", "1.1"));
        install.getChildFile("patch1/files/" + code).replaceWithText("patched rules");
        data.getChildFile("mymod/layer.json").create();
        data.getChildFile("mymod/layer.json").replaceWithText(Manifest("mymod", "0.1", "patch1"));
        data.getChildFile("mymod/files/" + scene).create();
        data.getChildFile("mymod/files/" + scene).replaceWithText("modded scene");
        install.getChildFile(ce::content::loadOrderName).replaceWithText(ce::content::EncodeLoadOrder({"patch1"}).toString());
        const auto shipped = ce::content::InstalledStack(base, "base-content", {install, data}, {});
        Check(shipped.ok() && shipped.enabled == juce::StringArray{"patch1"} && Read(shipped.resources, code) == "patched rules", "shipped order");
        const auto modded = ce::content::InstalledStack(base, "base-content", {install, data}, "patch1,mymod");
        Check(modded.ok() && Read(modded.resources, scene) == "modded scene" && Read(modded.resources, code) == "patched rules", "player mod");
        data.getChildFile("mymod/files/" + scene).replaceWithText("changed after load");
        Check(Read(modded.resources, scene) == "<missing>", "a file changed after composing is refused");
        temp.deleteRecursively();
    }
    // Connect-time check: same layers match; a missing or different layer is named.
    {
        const ce::gameplay::Compatibility server{"app", "1.0", contentAB, identitiesAB};
        const ce::gameplay::Compatibility same{"app", "1.0", contentAB, identitiesAB};
        Check(server.Matches(same.Encode()) && server.Mismatch(same.Encode()).isEmpty(), "same layers match");
        const ce::gameplay::Compatibility fewer{"app", "1.0", "other", {identitiesAB[0]}};
        const auto why = fewer.Mismatch(server.Encode());
        std::cout << "client view: " << why << std::endl;
        Check(!fewer.Matches(server.Encode()) && why.contains("missing here: b@2.0"), "missing layer named");
        auto changed = identitiesAB;
        changed.set(1, "b@2.1#feed");
        const ce::gameplay::Compatibility newer{"app", "1.0", "other2", changed};
        const auto diff = newer.Mismatch(server.Encode());
        std::cout << "client view: " << diff << std::endl;
        Check(diff.contains("b (2.1 here, 2.0 there)"), "different layer version named");
        const ce::gameplay::Compatibility none{"app", "1.0", {}, {}};
        Check(none.Matches(ce::gameplay::Compatibility{"app", "1.0", {}, {}}.Encode()), "no layers match");
    }
    if (failures == 0) std::cout << "ContentLayersSmoke passed." << std::endl;
    return failures == 0 ? 0 : 1;
}
