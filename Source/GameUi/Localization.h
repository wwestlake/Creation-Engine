#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <juce_core/juce_core.h>

namespace ce::localization
{
// A game's string table (docs/LOCALIZATION.md): its languages, each with an optional font asset for its script, and a text
// per key per language. Stored in the game's folder at localization/strings.json.
struct Language {
    juce::String code;   // "en", "fr", "ja" ...
    juce::String name;   // shown in a language menu: "English", "Deutsch"
    juce::String font;   // optional font asset reference (asset:<id>) used for all game UI text in this language
};

struct StringTable {
    static constexpr const char* entryPath = "localization/strings.json";
    static constexpr int kMaxLanguages = 64;
    static constexpr int kMaxKeys = 20000;

    std::vector<Language> languages;
    juce::String defaultLanguage;
    std::map<juce::String, std::map<juce::String, juce::String>> strings;   // key -> language -> text

    [[nodiscard]] const Language* Find(const juce::String& code) const;
    // The key's text in `language`, else in the default language, else "[key]" so a missing text is visible.
    [[nodiscard]] juce::String Text(const juce::String& key, const juce::String& language) const;
    bool Parse(const juce::String& json, juce::String& error);
    [[nodiscard]] juce::var ToVar() const;
    [[nodiscard]] juce::String ToJson() const { return juce::JSON::toString(ToVar()); }
    // Problems a designer should fix: keys missing a language's text, a default language that is not listed.
    [[nodiscard]] juce::StringArray Problems() const;
};

// The table and the language one game client (or the editor's play mode) shows. Any thread may read; the language changes
// at the player's request (engine_language_set) or when the table is replaced.
class Localizer final {
public:
    void SetTable(StringTable table);
    bool SetLanguage(const juce::String& code);   // false (unchanged) for a language the table does not have
    [[nodiscard]] juce::String Language() const;
    [[nodiscard]] juce::String Text(const juce::String& key) const;
    // A UI text value: "@key" is looked up, "@@..." is a literal "@...", anything else is shown as written.
    [[nodiscard]] juce::String Resolve(const juce::String& value) const;
    [[nodiscard]] juce::String Font() const;      // the current language's font asset, if it has one
    [[nodiscard]] std::uint64_t Revision() const { return revision_.load(std::memory_order_acquire); }
    [[nodiscard]] juce::var Describe() const;

private:
    mutable std::mutex mutex_;
    StringTable table_;
    juce::String language_;
    std::atomic<std::uint64_t> revision_{ 0 };
};
} // namespace ce::localization
