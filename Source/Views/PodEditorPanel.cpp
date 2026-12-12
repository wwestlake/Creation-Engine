#include "PodEditorPanel.h"

#include <algorithm>

namespace ce::views
{

namespace
{
node_system::NodeTypeRegistry CopyRegistry(const node_system::NodeLibraryRegistry& libraries)
{
    node_system::NodeTypeRegistry result;
    // Control-flow nodes (branch/sequence/for/while/break/continue/return)
    // are native to NodeSystem itself, not reflected from any FRust
    // plugin -- registerNodeLibraries() never sees them, so they have to
    // be added here explicitly or the palette never offers them at all,
    // even though frust_codegen.cpp has real lowering for every one.
    node_system::RegisterCoreControlFlowNodes(result);
    // Event nodes (On Tick/On Begin Play/On End Play) -- same reasoning:
    // structural, not FRust-reflected. See CompileAndLoad() below for
    // where these actually drive multi-entry compilation.
    node_system::RegisterCoreEventNodes(result);
    // Entity-self accessor + Bool/Int/String Variable Get/Set -- same
    // reasoning, plus these are host-extern calls (see
    // NodeTypeDescriptor::isHostExtern).
    node_system::RegisterCoreVariableNodes(result);
    // Asset Exists -- the first real capability node (Phase 8), gated by
    // "engine.asset.query" (documentation of intent; see
    // core_control_flow.h's note on why enforcement doesn't apply to
    // this first-party registration path).
    node_system::RegisterCoreCapabilityNodes(result);
    // Domain::Animation nodes (Animation Control plan Phase 2) -- same
    // reasoning as every registration above: structural/C++-native, not
    // FRust-reflected, so it has to be added to both this palette copy
    // and EngineFrustHost's own nodeLibraries_ explicitly, or the two
    // registries drift (confirmed real prior gap, see EngineFrustHost.cpp's
    // constructor comment).
    node_system::RegisterCoreAnimationNodes(result);
    // Domain::Input nodes (Input Binding System plan) -- same reasoning as
    // every registration above: structural/C++-native, not FRust-reflected,
    // so it has to be added to both this palette copy and EngineFrustHost's
    // own nodeLibraries_ explicitly, or the two registries drift.
    node_system::RegisterCoreInputNodes(result);
    for (const auto& [name, descriptor] : libraries.TypeRegistry().Types())
        result.Register(descriptor);
    return result;
}

juce::String KindLabel(frust::PodKind kind) { return kind == frust::PodKind::Processing ? "Processing" : "Behavior"; }

// Syntax highlighting for hand-typed Source Pods (Phase 8). Reuses
// JUCE's generic C-like lexer (CppTokeniserFunctions) for comments,
// strings, numbers, operators and brackets -- FRust's surface syntax is
// C-like enough that this is genuinely correct, not an approximation.
// The one thing it can't do on its own is recognize FRust's own
// keywords (they're not in C++'s reserved-word table), so identifiers
// it doesn't classify as a C++ keyword are re-checked against FRust's
// real keyword set (observed directly in this repo's .frust files --
// EngineLifecycle.frust, CoreNodes.frust/CoreNodesLibrary.frust -- plus
// the control-flow/type keywords FrustLang's own codegen supports).
bool IsFrustKeyword(const juce::String& token) {
    static const juce::StringArray kKeywords {
        "manifest", "use", "self", "extern", "pub", "fn", "node", "pure",
        "callable", "loop", "let", "if", "else", "while", "for", "return",
        "break", "continue", "true", "false",
        "i32", "i64", "f32", "f64", "bool", "String", "usize"
    };
    return kKeywords.contains(token);
}

class FrustCodeTokeniser final : public juce::CodeTokeniser {
public:
    int readNextToken(juce::CodeDocument::Iterator& source) override {
        auto start = source;
        const int tokenType = juce::CppTokeniserFunctions::readNextToken(source);
        if (tokenType == juce::CPlusPlusCodeTokeniser::tokenType_identifier) {
            juce::String token;
            while (start.getPosition() < source.getPosition()) token << start.nextChar();
            if (IsFrustKeyword(token)) return juce::CPlusPlusCodeTokeniser::tokenType_keyword;
        }
        return tokenType;
    }

    juce::CodeEditorComponent::ColourScheme getDefaultColourScheme() override {
        return juce::CPlusPlusCodeTokeniser().getDefaultColourScheme();
    }
};

struct Snippet { const char* label; const char* text; };
constexpr Snippet kSnippets[] = {
    { "node pure fn", "node pure pub fn name(value: i64) -> i64 = {\n    value\n}\n" },
    { "node callable fn", "node callable pub fn name() -> i64 = {\n    1\n}\n" },
    { "if / else", "if condition {\n    \n} else {\n    \n}\n" },
    { "while loop", "while condition {\n    \n}\n" },
    { "for loop", "for i in 0..10 {\n    \n}\n" },
    { "let binding", "let name = value;\n" },
};
}

PodEditorPanel::PodEditorPanel(frust::EngineFrustHost& frustHost, frust::PodCatalog& catalog,
                               creation::assets::ProjectSession& projectSession)
    : frustHost_(frustHost),
      catalog_(catalog),
      projectSession_(projectSession),
      registry_(CopyRegistry(frustHost.nodeLibraries())),
      palette_(registry_),
      graphView_(graph_, registry_)
{
    editTitle_.setFont(juce::Font(juce::FontOptions(18.0f)).boldened());
    editTitle_.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(editTitle_);

    hint_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(hint_);

    saveButton_.onClick = [this] { SaveContent(); };
    saveButton_.setTooltip("Save this Pod to the project -- the graph is the model, this is what makes it reopenable.");
    addAndMakeVisible(saveButton_);

    compileButton_.onClick = [this] { CompileAndLoad(); };
    compileButton_.setTooltip("Generate FRust, write it as a cached loadable pod, and load it -- not just preview text.");
    addAndMakeVisible(compileButton_);

    status_.setColour(juce::Label::textColourId, juce::Colour(0xff8ea0b7));
    addAndMakeVisible(status_);

    sourceView_.setMultiLine(true);
    sourceView_.setReadOnly(true);
    sourceView_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
    sourceView_.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0e1218));
    sourceView_.setColour(juce::TextEditor::textColourId, juce::Colour(0xffd7e3f0));
    sourceView_.setText("Compile to see generated FRust and validation errors here.", juce::dontSendNotification);
    addAndMakeVisible(sourceView_);

    graphView_.onSelectionChanged = [this](node_system::NodeId id) {
        if (onSelectedNodeChanged) onSelectedNodeChanged(id);
    };
    graphView_.onGraphChanged = [this] {
        status_.setText("Graph edited", juce::dontSendNotification);
        NoteGraphEdited();
    };
    // A node moved by dragging changes no wiring, so the drag's end is checked too.
    graphView_.addMouseListener(this, true);
    addChildComponent(palette_);
    addChildComponent(graphView_);

    frustTokeniser_ = std::make_unique<FrustCodeTokeniser>();
    sourceEditor_ = std::make_unique<juce::CodeEditorComponent>(sourceCodeDocument_, frustTokeniser_.get());
    sourceEditor_->setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain)));
    sourceEditor_->setColourScheme(frustTokeniser_->getDefaultColourScheme());
    addChildComponent(*sourceEditor_);

    for (const auto& snippet : kSnippets) snippetCombo_.addItem(snippet.label, snippetCombo_.getNumItems() + 1);
    snippetCombo_.setTextWhenNothingSelected("Snippet...");
    addChildComponent(snippetCombo_);
    insertSnippetButton_.onClick = [this] { InsertSnippet(); };
    addChildComponent(insertSnippetButton_);
}

void PodEditorPanel::NoteGraphEdited()
{
    if (graphView_.isVisible()) (void)history_.Checkpoint(graph_);
}

void PodEditorPanel::mouseUp(const juce::MouseEvent&) { NoteGraphEdited(); }

bool PodEditorPanel::SetSourceText(const juce::String& text)
{
    if (sourceEditor_ == nullptr || !sourceEditor_->isVisible()) return false;
    sourceCodeDocument_.replaceAllContent(text);
    return true;
}

void PodEditorPanel::graphRestored(const juce::String& what)
{
    graphView_.GraphReplaced();
    if (onSelectedNodeChanged) onSelectedNodeChanged(0);
    status_.setText(what, juce::dontSendNotification);
}

bool PodEditorPanel::UndoGraphEdit()
{
    if (!graphView_.isVisible() || !history_.Undo(graph_)) return false;
    graphRestored("Undo");
    return true;
}

bool PodEditorPanel::RedoGraphEdit()
{
    if (!graphView_.isVisible() || !history_.Redo(graph_)) return false;
    graphRestored("Redo");
    return true;
}

juce::var PodEditorPanel::DescribeGraph() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("panel", "behavior");
    object->setProperty("name", openName_);
    object->setProperty("graph", juce::String(node_system::SerializeGraph(graph_)));
    object->setProperty("history", history_.Describe());
    return juce::var(object);
}

bool PodEditorPanel::ReplaceGraph(const std::string& frgraph, juce::String& error)
{
    if (!graphView_.isVisible()) { error = "The open Pod is not a graph Pod."; return false; }
    std::string message;
    auto replaced = node_system::DeserializeGraph(frgraph, message);
    if (!replaced) { error = juce::String(message); return false; }
    const auto target = graph_.Target();
    graph_ = std::move(*replaced);
    graph_.SetTarget(target);
    graphRestored("Graph replaced");
    NoteGraphEdited();
    return true;
}

void PodEditorPanel::OpenPod(const juce::String& name) {
    const auto kind = catalog_.Kind(name);
    const auto mode = catalog_.AuthoringMode(name);
    openName_ = name;
    editTitle_.setText(KindLabel(kind) + " Pod: " + name, juce::dontSendNotification);
    sourceView_.setText("Compile to see generated FRust and validation errors here.", juce::dontSendNotification);

    const bool isSource = mode == frust::PodAuthoringMode::Source;
    if (isSource) {
        auto* entry = catalog_.FindEntry(name);
        sourceCodeDocument_.replaceAllContent(entry ? entry->sourceText : juce::String());
        status_.setText("Editing FRust source directly", juce::dontSendNotification);
    } else {
        // Graph holds unique_ptr<Node> internally -- it move-assigns, it
        // does not copy-assign. An independent editing copy (so Save
        // doesn't alias the catalog's stored graph while you're still
        // mid-edit) goes through the same .frgraph round-trip Save uses,
        // not a direct assignment.
        node_system::Graph& stored = catalog_.GetOrCreateGraph(name, kind);
        std::string error;
        auto copy = node_system::DeserializeGraph(node_system::SerializeGraph(stored), error);
        if (!copy) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Cannot Open Pod",
                                                    "Could not load \"" + name + "\": " + juce::String(error));
            return;
        }
        graph_ = std::move(*copy);
        graphView_.GraphReplaced();
        history_.Reset(graph_);
        status_.setText(juce::String(static_cast<int>(registry_.Types().size())) + " FRust nodes available", juce::dontSendNotification);
    }

    palette_.setVisible(!isSource);
    graphView_.setVisible(!isSource);
    sourceEditor_->setVisible(isSource);
    snippetCombo_.setVisible(isSource);
    insertSnippetButton_.setVisible(isSource);
    resized();

    if (onOpenPodChanged) onOpenPodChanged(openName_);
    if (onSelectedNodeChanged) onSelectedNodeChanged(0);
}

void PodEditorPanel::SaveContent() {
    if (openName_.isEmpty()) return;
    auto* entry = catalog_.FindEntry(openName_);
    if (entry == nullptr) return;

    if (entry->authoringMode == frust::PodAuthoringMode::Source) {
        entry->sourceText = sourceCodeDocument_.getAllContent();
    } else {
        // Same round-trip as OpenPod, in reverse -- the catalog gets an
        // independent copy, so graph_ (and this editor) keeps working
        // unaffected by whatever the catalog does with its own copy
        // afterward.
        std::string error;
        auto copy = node_system::DeserializeGraph(node_system::SerializeGraph(graph_), error);
        if (!copy) {
            status_.setText("Save failed: " + juce::String(error), juce::dontSendNotification);
            status_.setColour(juce::Label::textColourId, juce::Colour(0xffff6b6b));
            return;
        }
        entry->graph = std::move(*copy);
    }

    juce::String persistError;
    if (!catalog_.Save(projectSession_, openName_, persistError)) {
        status_.setText("Saved locally, but could not persist to the project: " + persistError, juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffffb454));
        return;
    }
    status_.setText("Saved \"" + openName_ + "\"", juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, juce::Colour(0xff67e8a5));
    if (onSaved) onSaved(openName_);
}

void PodEditorPanel::CompileAndLoad() {
    if (openName_.isEmpty()) return;
    auto* entry = catalog_.FindEntry(openName_);
    if (entry == nullptr) return;

    std::string frustSource;

    if (entry->authoringMode == frust::PodAuthoringMode::Source) {
        // A Source Pod's model IS its FRust text directly -- no
        // graph-to-text step, no manifest/exposeAsNode injection (the
        // author writes `manifest "...";` and `node pure`/`node
        // callable` themselves, same as EngineLifecycle.frust and
        // CoreNodes.frust do). Invalid syntax surfaces exactly the same
        // way it would for a Graph Pod: at the load step below, via the
        // JIT compiler's own error text -- never blocks typing.
        frustSource = sourceCodeDocument_.getAllContent().toStdString();
        sourceView_.setText(sourceCodeDocument_.getAllContent(), juce::dontSendNotification);
        if (juce::String(frustSource).trim().isEmpty()) {
            status_.setText("Nothing to compile", juce::dontSendNotification);
            return;
        }
    } else {

        std::string compileError;
        if (!frust::CompilePodSource(openName_.toStdString(), *entry, graph_, frustHost_.nodeLibraries(),
                                     frustSource, compileError)) {
            sourceView_.setText(juce::String(compileError), juce::dontSendNotification);
            status_.setText("Compile failed", juce::dontSendNotification);
            status_.setColour(juce::Label::textColourId, juce::Colour(0xffff6b6b));
            return;
        }
        sourceView_.setText(juce::String(frustSource), juce::dontSendNotification);
    }

    // The cached loadable pod, today, is the generated FRust source file
    // itself -- loaded through the same PluginRuntime::load() JIT path
    // loadBundled() already uses for EngineLifecycle.frust. This is not
    // yet the AOT-compiled native binary docs/BEHAVIOR_COMPONENT_MODEL.md
    // section 4 describes as the eventual ship artifact; that needs a
    // verified frust_compiler.exe CLI contract this pass didn't invest in
    // guessing at. What matters today -- the running behavior never
    // recompiles on every tick -- already holds: compiling happens once,
    // here, not during EngineFrustHost::tick().
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const auto behaviorsDir = executable.getParentDirectory().getChildFile("plugins").getChildFile("behaviors");
    if (!behaviorsDir.createDirectory().wasOk()) {
        status_.setText("Compiled, but could not create the behaviors cache directory", juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffff6b6b));
        return;
    }
    const auto cachedFile = behaviorsDir.getChildFile(openName_ + ".frust");
    if (!cachedFile.replaceWithText(frustSource)) {
        status_.setText("Compiled, but could not write the cached pod file", juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffff6b6b));
        return;
    }

    std::string loadError;
    if (!frustHost_.loadObjectBehavior(openName_.toStdString(), cachedFile.getFullPathName().toStdString(), loadError)) {
        // Reloading an already-loaded pod isn't supported yet (see
        // BEHAVIOR_COMPONENT_MODEL.md section 7's hot-reload item) -- a
        // second Compile of the same Pod is expected to fail here until
        // that's built, not a new bug.
        status_.setText("Compiled, but failed to load: " + juce::String(loadError), juce::dontSendNotification);
        status_.setColour(juce::Label::textColourId, juce::Colour(0xffffb454));
        return;
    }

    catalog_.SetCompiledPodPath(openName_, cachedFile.getFullPathName());
    status_.setText("Compiled and loaded \"" + openName_ + "\"", juce::dontSendNotification);
    status_.setColour(juce::Label::textColourId, juce::Colour(0xff67e8a5));
}

void PodEditorPanel::InsertSnippet() {
    const int index = snippetCombo_.getSelectedItemIndex();
    if (index < 0 || static_cast<size_t>(index) >= std::size(kSnippets)) return;
    sourceEditor_->insertTextAtCaret(kSnippets[static_cast<size_t>(index)].text);
    snippetCombo_.setSelectedItemIndex(-1, juce::dontSendNotification);
    sourceEditor_->grabKeyboardFocus();
}

void PodEditorPanel::resized()
{
    // No Pod has ever been opened yet -- this panel's dock tab shouldn't
    // even exist in that state (see MainComponent::EnsurePodPanelsOpen),
    // but a defensive no-op guard costs nothing if resized() somehow runs
    // before the first OpenPod() call.
    if (openName_.isEmpty()) return;

    auto area = getLocalBounds().reduced(16, 12);

    auto header = area.removeFromTop(48);
    auto headerTop = header.removeFromTop(24);
    editTitle_.setBounds(headerTop);
    hint_.setBounds(header.removeFromTop(24));

    auto footer = area.removeFromBottom(150);
    auto footerHeader = footer.removeFromTop(26);
    saveButton_.setBounds(footerHeader.removeFromLeft(80));
    footerHeader.removeFromLeft(8);
    compileButton_.setBounds(footerHeader.removeFromLeft(100));
    footerHeader.removeFromLeft(8);
    status_.setBounds(footerHeader);
    sourceView_.setBounds(footer.reduced(0, 4));
    area.removeFromBottom(8);

    if (catalog_.AuthoringMode(openName_) == frust::PodAuthoringMode::Source) {
        auto snippetRow = area.removeFromTop(26);
        insertSnippetButton_.setBounds(snippetRow.removeFromRight(60).reduced(1));
        snippetRow.removeFromRight(4);
        snippetCombo_.setBounds(snippetRow.removeFromRight(160).reduced(1));
        area.removeFromTop(4);
        sourceEditor_->setBounds(area);
        return;
    }

    auto left = area.removeFromLeft(190);
    palette_.setBounds(left);
    area.removeFromLeft(8);
    graphView_.setBounds(area);
}

void PodEditorPanel::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff10141a));
}

} // namespace ce::views
