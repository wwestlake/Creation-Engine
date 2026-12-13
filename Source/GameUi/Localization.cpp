#include "GameUi/Localization.h"

namespace ce::localization
{
namespace
{
// The language the player last chose in this process: a start menu's choice carries into the game it launches.
std::mutex preferredMutex;
juce::String preferredLanguage;
}

const Language* StringTable::Find(const juce::String& code) const
{
    for (const auto& language : languages)
        if (language.code == code) return &language;
    return nullptr;
}

juce::String StringTable::Text(const juce::String& key, const juce::String& language) const
{
    if (const auto found = strings.find(key); found != strings.end()) {
        if (const auto text = found->second.find(language); text != found->second.end() && text->second.isNotEmpty()) return text->second;
        if (const auto text = found->second.find(defaultLanguage); text != found->second.end()) return text->second;
    }
    return "[" + key + "]";
}

bool StringTable::Parse(const juce::String& json, juce::String& error)
{
    juce::var root;
    if (const auto result = juce::JSON::parse(json, root); result.failed() || !root.isObject()) {
        error = "The string table is not a JSON object: " + result.getErrorMessage();
        return false;
    }
    StringTable parsed;
    if (const auto* list = root.getProperty("languages", {}).getArray()) {
        for (const auto& item : *list) {
            Language language{ item.getProperty("code", "").toString().trim(), item.getProperty("name", "").toString(),
                               item.getProperty("font", "").toString() };
            if (language.code.isEmpty() || language.code.length() > 16 || parsed.Find(language.code) != nullptr) {
                error = "Each language needs a unique code of up to 16 characters.";
                return false;
            }
            if (language.name.isEmpty()) language.name = language.code;
            parsed.languages.push_back(std::move(language));
            if (static_cast<int>(parsed.languages.size()) > kMaxLanguages) { error = "A string table holds at most 64 languages."; return false; }
        }
    }
    parsed.defaultLanguage = root.getProperty("defaultLanguage", "").toString();
    if (parsed.defaultLanguage.isEmpty() && !parsed.languages.empty()) parsed.defaultLanguage = parsed.languages.front().code;
    if (auto* strings = root.getProperty("strings", {}).getDynamicObject()) {
        for (const auto& [key, texts] : strings->getProperties()) {
            const auto name = key.toString();
            if (name.isEmpty() || name.length() > 128) { error = "String keys are 1 to 128 characters."; return false; }
            auto& entry = parsed.strings[name];
            if (auto* object = texts.getDynamicObject())
                for (const auto& [code, text] : object->getProperties()) {
                    if (text.toString().length() > 16384) { error = "The text of \"" + name + "\" is over 16384 characters."; return false; }
                    entry[code.toString()] = text.toString();
                }
            if (static_cast<int>(parsed.strings.size()) > kMaxKeys) { error = "A string table holds at most 20000 keys."; return false; }
        }
    }
    *this = std::move(parsed);
    return true;
}

juce::var StringTable::ToVar() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("formatVersion", 1);
    root->setProperty("kind", "djehuti.string-table");
    juce::Array<juce::var> list;
    for (const auto& language : languages) {
        auto* item = new juce::DynamicObject();
        item->setProperty("code", language.code);
        item->setProperty("name", language.name);
        if (language.font.isNotEmpty()) item->setProperty("font", language.font);
        list.add(juce::var(item));
    }
    root->setProperty("languages", list);
    root->setProperty("defaultLanguage", defaultLanguage);
    auto* strings_ = new juce::DynamicObject();
    for (const auto& [key, texts] : strings) {
        auto* object = new juce::DynamicObject();
        for (const auto& [code, text] : texts) object->setProperty(code, text);
        strings_->setProperty(key, juce::var(object));
    }
    root->setProperty("strings", juce::var(strings_));
    return juce::var(root);
}

juce::StringArray StringTable::Problems() const
{
    juce::StringArray problems;
    if (!languages.empty() && Find(defaultLanguage) == nullptr) problems.add("The default language \"" + defaultLanguage + "\" is not listed.");
    for (const auto& language : languages) {
        int missing = 0;
        for (const auto& [key, texts] : strings)
            if (const auto text = texts.find(language.code); text == texts.end() || text->second.isEmpty()) ++missing;
        if (missing > 0) problems.add(language.name + " is missing " + juce::String(missing) + " text(s).");
    }
    return problems;
}

void Localizer::SetTable(StringTable table)
{
    std::lock_guard lock(mutex_);
    table_ = std::move(table);
    juce::String preferred;
    { std::lock_guard preferredLock(preferredMutex); preferred = preferredLanguage; }
    if (preferred.isNotEmpty() && table_.Find(preferred) != nullptr) language_ = preferred;
    else if (table_.Find(language_) == nullptr) language_ = table_.defaultLanguage;
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

bool Localizer::SetLanguage(const juce::String& code)
{
    std::lock_guard lock(mutex_);
    if (table_.Find(code) == nullptr) return false;
    { std::lock_guard preferredLock(preferredMutex); preferredLanguage = code; }
    if (language_ != code) { language_ = code; revision_.fetch_add(1, std::memory_order_acq_rel); }
    return true;
}

juce::String Localizer::Language() const { std::lock_guard lock(mutex_); return language_; }

juce::String Localizer::Text(const juce::String& key) const { std::lock_guard lock(mutex_); return table_.Text(key, language_); }

juce::String Localizer::Resolve(const juce::String& value) const
{
    if (!value.startsWithChar('@')) return value;
    if (value.startsWith("@@")) return value.substring(1);
    return Text(value.substring(1));
}

juce::String Localizer::Font() const
{
    std::lock_guard lock(mutex_);
    const auto* language = table_.Find(language_);
    return language != nullptr ? language->font : juce::String();
}

juce::var Localizer::Describe() const
{
    std::lock_guard lock(mutex_);
    auto* result = new juce::DynamicObject();
    result->setProperty("language", language_);
    result->setProperty("defaultLanguage", table_.defaultLanguage);
    juce::Array<juce::var> codes;
    for (const auto& language : table_.languages) codes.add(language.code);
    result->setProperty("languages", codes);
    result->setProperty("keys", static_cast<int>(table_.strings.size()));
    if (const auto* language = table_.Find(language_); language != nullptr && language->font.isNotEmpty()) result->setProperty("font", language->font);
    juce::Array<juce::var> problems;
    for (const auto& problem : table_.Problems()) problems.add(problem);
    result->setProperty("problems", problems);
    return juce::var(result);
}
} // namespace ce::localization
