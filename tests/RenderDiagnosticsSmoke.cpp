// RenderDiagnostics: off unless DJEHUTI_RENDER_DIAG names a directory; when on, one flushed JSON line per record, plus shader dumps.
#include "Diagnostics/RenderDiagnostics.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using ce::diagnostics::RenderDiagnostics;

static void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "RenderDiagnosticsSmoke failure: %s\n", message); std::exit(1); }
}

int main(int argc, char** argv)
{
    const bool expectEnabled = argc > 1 && std::strcmp(argv[1], "enabled") == 0;
    Expect(RenderDiagnostics::Enabled() == expectEnabled, "the enabled flag must follow DJEHUTI_RENDER_DIAG");
    const char* directory = std::getenv("DJEHUTI_RENDER_DIAG_EXPECTED_DIR");
    auto& diag = RenderDiagnostics::Instance();

    if (!expectEnabled) {
        diag.Event("test", { { "k", 1 } });
        { RenderDiagnostics::ScopedBlock block("disabled", 0.0); }
        Expect(diag.DumpText("glsl/x.frag", "void main(){}").isEmpty(), "a disabled dump must write nothing");
        Expect(directory == nullptr || !juce::File(juce::String::fromUTF8(directory)).getChildFile("render_diag.jsonl").exists(),
               "a disabled run must not create a log");
        return 0;
    }

    diag.LogFile().deleteFile();   // a previous run's records would break the line count; nothing has been written yet in this process
    diag.Event("test", { { "k", 1 }, { "text", "line\nbreak \"quoted\"" } });
    { RenderDiagnostics::ScopedBlock block("slow block", 0.0); block.Detail("detail"); }
    { RenderDiagnostics::ScopedBlock block("fast block", 100000.0); }
    const auto dumped = diag.DumpText("glsl/x.frag", "void main(){}");
    Expect(dumped.isNotEmpty() && juce::File(dumped).loadFileAsString() == "void main(){}", "a dump must be readable back");

    // Read the log while this process still has it open: every line must be complete, valid JSON. Records are written by a
    // thread of their own, so give it time to catch up.
    juce::StringArray lines;
    for (int attempt = 0; attempt < 250; ++attempt) {
        const auto written = diag.LogFile().loadFileAsString();
        lines = juce::StringArray::fromLines(written.trim());
        if (lines.size() >= 2 && written.endsWithChar('\n')) break;
        juce::Thread::sleep(20);
    }
    Expect(lines.size() == 2, "expected exactly the test record and the slow block (the fast block is below its threshold)");
    for (const auto& line : lines) {
        const auto parsed = juce::JSON::parse(line);
        Expect(parsed.isObject(), "a record must be one JSON object per line");
        Expect(parsed.hasProperty("t") && parsed.hasProperty("cat") && parsed.hasProperty("wall"), "a record carries time and category");
    }
    Expect(juce::JSON::parse(lines[0])["text"].toString().contains("quoted"), "text with a line break stays on one line");
    Expect(juce::JSON::parse(lines[1])["what"].toString() == "slow block", "the slow block is recorded");
    return 0;
}
