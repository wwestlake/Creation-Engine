// Dumps the exact GLSL (host vertex + fragment shaders with the material graph injected) for every .frgraph / .material graph in a directory,
// plus a usage summary per material. No window or GL context needed. Usage: MaterialGlslDump <graphDir> <outDir>
#include <JuceHeader.h>

#include "Render/Shaders/ShaderComposer.h"

#include <creation/material/material_compiler.h>
#include <creation/material/material_nodes.h>
#include <node_system/frgraph_serialization.h>

#include <iostream>

namespace ns = ce::node_system;

static int Count(const juce::String& text, const juce::String& needle)
{
    int count = 0;
    for (int at = text.indexOf(needle); at >= 0; at = text.indexOf(at + needle.length(), needle)) ++count;
    return count;
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (argc < 3) { std::cerr << "usage: MaterialGlslDump <graphDir> <outDir>\n"; return 2; }
    const juce::File graphDir(juce::String::fromUTF8(argv[1])), outDir(juce::String::fromUTF8(argv[2]));
    outDir.createDirectory();
    ns::NodeTypeRegistry registry;
    ce::material::RegisterMaterialNodes(registry);
    ce::ShaderComposer composer(juce::File(CE_SHADER_SOURCE_DIR));
    juce::Array<juce::var> summary;
    int failures = 0;
    for (const auto& file : graphDir.findChildFiles(juce::File::findFiles, false, "*.frgraph;*.material")) {
        std::string error;
        auto text = file.loadFileAsString();
        if (file.hasFileExtension("material")) text = juce::JSON::parse(text)["graph"].toString();   // the Engine's stored document wraps the graph text
        auto graph = ns::DeserializeGraph(text.toStdString(), error);
        if (!graph) { std::cerr << file.getFileName() << ": " << error << "\n"; ++failures; continue; }
        const auto compiled = ce::material::CompileMaterialGraph(*graph, registry);
        if (!compiled.ok) {
            std::cerr << file.getFileName() << ": does not compile: " << (compiled.errors.empty() ? "" : compiled.errors.front()) << "\n";
            ++failures;
            continue;
        }
        const juce::String materialSource = juce::String(compiled.source.declarations) + "\n" + juce::String(compiled.source.evaluateFunction) + "\n"
                                            + juce::String(compiled.source.vertexFunction);
        const auto vertex = composer.ComposeForDiagnostics("programs/material_host.vert", {}, materialSource);
        const auto fragment = composer.ComposeForDiagnostics("programs/material_host.frag", {}, materialSource);
        const auto stem = file.getFileNameWithoutExtension();
        outDir.getChildFile(stem + ".vert").replaceWithText(vertex);
        outDir.getChildFile(stem + ".frag").replaceWithText(fragment);
        outDir.getChildFile(stem + ".material_fragment_part.glsl").replaceWithText(materialSource);
        auto* entry = new juce::DynamicObject();
        entry->setProperty("material", stem);
        entry->setProperty("vertexLines", Count(vertex, "\n"));
        entry->setProperty("fragmentLines", Count(fragment, "\n"));
        entry->setProperty("materialPartLines", Count(materialSource, "\n"));
        entry->setProperty("texture(", Count(materialSource, "texture("));
        entry->setProperty("textureBindings", static_cast<int>(compiled.source.textures.size()));
        entry->setProperty("loopsInMaterialPart", Count(materialSource, "for (") + Count(materialSource, "for("));
        entry->setProperty("loopsInFragment", Count(fragment, "for (") + Count(fragment, "for("));
        entry->setProperty("uniformDeclarations", Count(materialSource, "uniform "));
        summary.add(juce::var(entry));
    }
    outDir.getChildFile("usage_summary.json").replaceWithText(juce::JSON::toString(juce::var(summary), false));
    std::cout << summary.size() << " materials dumped, " << failures << " failed\n";
    return failures == 0 ? 0 : 1;
}
