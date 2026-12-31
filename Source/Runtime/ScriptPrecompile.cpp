#include "Runtime/ScriptPrecompile.h"

#include "Assets/GameResources.h"
#include "Frust/EngineFrustHost.h"
#include "engine/world.h"
#include "Runtime/RuntimeWorldRunner.h"

#include <set>

namespace ce::runtime
{
juce::File FindScriptCompiler()
{
#if JUCE_DEBUG
    auto folder = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    for (int depth = 0; depth < 4; ++depth, folder = folder.getParentDirectory()) {
        const auto compiler = folder.getChildFile("script-compiler").getChildFile("CreationEngineServer.exe");
        if (compiler.existsAsFile()) return compiler;
    }
#endif
    return {};
}

bool RunScriptCompiler(const juce::StringArray& arguments)
{
    const auto compiler = FindScriptCompiler();
    if (compiler == juce::File{}) return false;
    juce::StringArray command{compiler.getFullPathName(), "--prepare-game-scripts"};
    command.addArray(arguments);
    const auto began = juce::Time::getMillisecondCounterHiRes();
    juce::ChildProcess process;
    if (!process.start(command, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr)) return false;
    const auto output = process.readAllProcessOutput(); // drained, or a chatty child would block on a full pipe
    process.waitForProcessToFinish(-1);
    const bool ok = process.getExitCode() == 0;
    juce::Logger::writeToLog("[startup] optimised script compiler " + juce::String(ok ? "finished" : "failed") + " in "
        + juce::String((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0, 2) + " s"
        + (ok ? juce::String() : "\n" + output));
    return ok;
}

namespace
{
bool compilePlugins(const RuntimeGameSource& source, juce::String& error)
{
    if (source.contentError.isNotEmpty()) { error = source.contentError; return false; }
    if (!source.readPlugins) return true;
    plugins::Catalog catalog;
    if (!source.readPlugins(catalog, error)) return false;
    frust_plugin_host_set_application_identity("creation-engine");
    const auto readSibling = [&source](const std::string& name, std::string& text) {
        return source.readModule && source.readModule("plugins/" + name, text);
    };
    std::set<std::string> prepared;
    for (bool server : {true, false}) {
        for (const auto* plugin : catalog.LoadOrder(server)) {
            if (!prepared.insert(plugin->name).second) continue;
            std::string problem;
            if (!frust::EngineFrustHost::cacheGamePlugin(plugin->name, plugin->source, readSibling, problem)) {
                error = "Plugin " + juce::String(plugin->name) + ": " + juce::String(problem);
                return false;
            }
        }
    }
    return true;
}

// ui/interfaces.json names the interface script; its `use self::x;` siblings lie beside it (GameUi::Session::compile).
bool compileInterfaceScript(const assets::GameResources& resources, const project::GameDocumentInfo& game, juce::String& error)
{
    const auto root = game.assetRoot();
    juce::MemoryBlock bytes;
    if (!resources || !resources.read(root + "ui/interfaces.json", bytes)) return true; // a game without interfaces
    const auto entry = juce::JSON::parse(bytes.toString()).getProperty("script", {}).toString();
    juce::MemoryBlock script;
    if (entry.isEmpty() || !resources.read(root + entry, script)) return true;
    const auto folder = root + entry.upToLastOccurrenceOf("/", true, false);
    const auto readSibling = [&](const std::string& name, std::string& text) {
        juce::MemoryBlock module;
        if (!resources.read(folder + juce::String(name), module)) return false;
        text = module.toString().toStdString();
        return true;
    };
    std::string problem;
    if (frust::EngineFrustHost::cacheGamePlugin(entry.toStdString(), script.toString().toStdString(), readSibling, problem))
        return true;
    error = "Interface script " + entry + ": " + juce::String(problem);
    return false;
}
}

bool CompileGameScripts(const RuntimeGameSource& source, const assets::GameResources& resources,
                        const project::GameDocumentInfo& game, juce::String& error)
{
    {
        engine::World world;
        frust::EngineFrustHost host(world, true);
        std::string problem;
        if (!host.loadBundled(problem)) { error = problem; return false; }
    }
    if (!compilePlugins(source, error)) return false;
    // Its functions are linked only inside an interface session, so a failure here is reported and not fatal.
    if (juce::String problem; !compileInterfaceScript(resources, game, problem)) juce::Logger::writeToLog(problem);
    return true;
}
}
