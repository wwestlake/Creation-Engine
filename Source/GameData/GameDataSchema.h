#pragma once

#include "engine/persistence.h"

#include <juce_core/juce_core.h>

#include <optional>
#include <string>
#include <vector>

// Game-defined persistent data. The game declares databases made of collections ("tables"); the Engine knows nothing
// about what they mean. A schema is a JSON document that lives in the game project (VFS), is validated here and maps
// onto the native persistence library's SessionSchema (typed fields, primary IDs, secondary/composite indexes).
//
//   {
//     "format": 1, "name": "materials", "scope": "authored" | "runtime", "version": 1,
//     "collections": {
//       "subjects": {
//         "fields": {
//           "label": {"type": "string", "required": true, "maxLength": 80},
//           "hardness": {"type": "real", "min": 0, "max": 10, "default": 0},
//           "class": {"type": "string", "enum": ["mineral", "rock"]},
//           "host": {"type": "string", "nullable": true, "references": "subjects"}
//         },
//         "indexes": {"by_class": {"fields": ["class", "label"]}, "by_code": {"fields": ["code"], "unique": true}}
//       }
//     }
//   }
namespace ce::gamedata
{
enum class Scope { authored, runtime, application };

struct FieldSpec {
    std::string name;
    persistence::FieldType type = persistence::FieldType::String;
    bool required = false;
    bool nullable = false;
    juce::var defaultValue;               // void when the field has no default
    std::optional<double> minimum;        // integer and real
    std::optional<double> maximum;
    std::optional<int> maxLength;         // string (UTF-8 bytes) and binary (bytes)
    std::vector<juce::var> allowed;       // enumeration, empty = unrestricted
    std::string references;               // collection whose record ID this string field names
};

struct IndexSpec {
    std::string name;
    std::vector<std::string> fields;
    std::vector<bool> descending;         // empty = ascending on every field
    bool unique = false;
};

struct CollectionSpec {
    std::string name;
    std::vector<FieldSpec> fields;
    std::vector<IndexSpec> indexes;
    bool allowBinary = false;             // a record may carry an opaque binary payload
    [[nodiscard]] const FieldSpec* Field(const std::string& field) const;
    // A nullable field in a unique index is left absent when unset (the native unique index treats null as a value, so
    // two unset records would collide); it is then not "required" natively.
    [[nodiscard]] bool UniqueNullable(const std::string& field) const;
};

struct DatabaseSchema {
    std::string name;
    Scope scope = Scope::authored;
    std::uint64_t version = 1;
    std::vector<CollectionSpec> collections;
    [[nodiscard]] const CollectionSpec* Collection(const std::string& collection) const;
    bool operator==(const DatabaseSchema& other) const;
};

[[nodiscard]] bool ValidName(const std::string& name);

// Parse and validate. On failure `error` names the offending collection/field.
bool ParseSchema(const juce::var& document, DatabaseSchema& schema, std::string& error);
bool ParseSchemaText(const juce::String& text, DatabaseSchema& schema, std::string& error);
[[nodiscard]] juce::var SchemaToJson(const DatabaseSchema& schema);

// The native session schema for a database. Namespace is "game.<database>".
[[nodiscard]] persistence::NamespaceId NamespaceOf(const DatabaseSchema& schema);
[[nodiscard]] persistence::SessionSchema ToSessionSchema(const DatabaseSchema& schema);
// The same, for several databases merged into one session (the runtime session shared with the world checkpoint).
[[nodiscard]] persistence::SessionSchema ToSessionSchema(const std::vector<DatabaseSchema>& schemas);

// Field value conversions between JSON and the native variant.
bool ToFieldValue(const FieldSpec& spec, const juce::var& value, persistence::FieldValue& out, std::string& error);
[[nodiscard]] juce::var FromFieldValue(const persistence::FieldValue& value);

// Validate a record's fields against the collection: unknown fields are rejected, defaults applied, constraints
// checked. `fields` must be a JSON object. References are checked by the store, not here.
bool NormalizeRecord(const CollectionSpec& collection, const juce::var& fields, persistence::RecordData& data,
                     std::string& error);
[[nodiscard]] juce::var RecordToJson(const CollectionSpec& collection, const persistence::Record& record);
} // namespace ce::gamedata
