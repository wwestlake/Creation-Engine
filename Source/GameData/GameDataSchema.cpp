#include "GameDataSchema.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ce::gamedata
{
using namespace persistence;

namespace
{
const char* TypeName(FieldType type)
{
    switch (type) {
        case FieldType::Boolean: return "bool";
        case FieldType::Integer: return "int";
        case FieldType::Real: return "real";
        case FieldType::String: return "string";
        case FieldType::Binary: return "binary";
    }
    return "string";
}

bool ParseType(const juce::String& text, FieldType& type)
{
    if (text == "bool") type = FieldType::Boolean;
    else if (text == "int") type = FieldType::Integer;
    else if (text == "real") type = FieldType::Real;
    else if (text == "string") type = FieldType::String;
    else if (text == "binary") type = FieldType::Binary;
    else return false;
    return true;
}

bool Fail(std::string& error, std::string message)
{
    error = std::move(message);
    return false;
}

bool IsInteger(const juce::var& value)
{
    if (value.isInt() || value.isInt64()) return true;
    if (value.isDouble()) {
        const double number = value;
        return std::isfinite(number) && number == std::floor(number) && std::fabs(number) < 9.0e15;
    }
    return false;
}

std::optional<double> OptionalNumber(const juce::var& object, const char* name)
{
    const auto value = object.getProperty(juce::Identifier(name), {});
    if (value.isVoid()) return std::nullopt;
    return static_cast<double>(value);
}
} // namespace

bool ValidName(const std::string& name)
{
    if (name.empty() || name.size() > 64 || !(name[0] >= 'a' && name[0] <= 'z')) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

bool CollectionSpec::UniqueNullable(const std::string& field) const
{
    const auto* spec = Field(field);
    if (!spec || !spec->nullable || spec->required || !spec->defaultValue.isVoid()) return false;
    return std::any_of(indexes.begin(), indexes.end(), [&](const IndexSpec& index) {
        return index.unique && std::find(index.fields.begin(), index.fields.end(), field) != index.fields.end();
    });
}

const FieldSpec* CollectionSpec::Field(const std::string& field) const
{
    const auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& item) { return item.name == field; });
    return found == fields.end() ? nullptr : &*found;
}

const CollectionSpec* DatabaseSchema::Collection(const std::string& collection) const
{
    const auto found = std::find_if(collections.begin(), collections.end(), [&](const auto& item) { return item.name == collection; });
    return found == collections.end() ? nullptr : &*found;
}

bool DatabaseSchema::operator==(const DatabaseSchema& other) const
{
    return juce::JSON::toString(SchemaToJson(*this), true) == juce::JSON::toString(SchemaToJson(other), true);
}

bool ParseSchema(const juce::var& document, DatabaseSchema& schema, std::string& error)
{
    schema = {};
    if (!document.isObject()) return Fail(error, "A schema must be a JSON object.");
    if (static_cast<int>(document.getProperty("format", 0)) != 1) return Fail(error, "Unsupported schema format (expected 1).");
    schema.name = document.getProperty("name", {}).toString().toStdString();
    if (!ValidName(schema.name)) return Fail(error, "Database name must be lowercase letters, digits and underscores, starting with a letter.");
    const auto scope = document.getProperty("scope", "authored").toString();
    if (scope == "authored") schema.scope = Scope::authored;
    else if (scope == "runtime") schema.scope = Scope::runtime;
    else if (scope == "application") schema.scope = Scope::application;
    else return Fail(error, "Scope must be \"authored\", \"runtime\" or \"application\".");
    const auto version = document.getProperty("version", 1);
    if (!IsInteger(version) || static_cast<juce::int64>(version) < 1) return Fail(error, "Schema version must be a positive integer.");
    schema.version = static_cast<std::uint64_t>(static_cast<juce::int64>(version));

    const auto* collections = document.getProperty("collections", {}).getDynamicObject();
    if (!collections || collections->getProperties().size() == 0) return Fail(error, "A schema needs at least one collection.");
    for (const auto& entry : collections->getProperties()) {
        CollectionSpec collection;
        collection.name = entry.name.toString().toStdString();
        if (!ValidName(collection.name)) return Fail(error, "Invalid collection name \"" + collection.name + "\".");
        const auto& body = entry.value;
        if (!body.isObject()) return Fail(error, "Collection \"" + collection.name + "\" must be an object.");
        collection.allowBinary = static_cast<bool>(body.getProperty("binary", false));
        if (const auto* fields = body.getProperty("fields", {}).getDynamicObject()) {
            for (const auto& item : fields->getProperties()) {
                FieldSpec field;
                field.name = item.name.toString().toStdString();
                const auto where = "Field \"" + collection.name + "." + field.name + "\"";
                if (!ValidName(field.name)) return Fail(error, "Invalid field name " + where + ".");
                if (!item.value.isObject()) return Fail(error, where + " must be an object.");
                if (!ParseType(item.value.getProperty("type", {}).toString(), field.type))
                    return Fail(error, where + " needs a type of bool, int, real, string or binary.");
                field.required = static_cast<bool>(item.value.getProperty("required", false));
                field.nullable = static_cast<bool>(item.value.getProperty("nullable", false));
                field.defaultValue = item.value.getProperty("default", {});
                field.minimum = OptionalNumber(item.value, "min");
                field.maximum = OptionalNumber(item.value, "max");
                if (const auto length = item.value.getProperty("maxLength", {}); !length.isVoid()) {
                    if (!IsInteger(length) || static_cast<int>(length) < 1) return Fail(error, where + " has an invalid maxLength.");
                    field.maxLength = static_cast<int>(length);
                }
                if (const auto* allowed = item.value.getProperty("enum", {}).getArray())
                    for (const auto& value : *allowed) field.allowed.push_back(value);
                field.references = item.value.getProperty("references", {}).toString().toStdString();
                if ((field.minimum || field.maximum) && field.type != FieldType::Integer && field.type != FieldType::Real)
                    return Fail(error, where + " has min/max but is not numeric.");
                if (!field.references.empty() && field.type != FieldType::String)
                    return Fail(error, where + " references a record ID, so it must be a string.");
                if (field.required && field.nullable) return Fail(error, where + " cannot be both required and nullable.");
                persistence::FieldValue probe;
                if (!field.defaultValue.isVoid() && !field.defaultValue.isUndefined()) {
                    std::string ignored;
                    FieldSpec plain = field;
                    plain.defaultValue = juce::var();
                    if (!ToFieldValue(plain, field.defaultValue, probe, ignored))
                        return Fail(error, where + " has a default that does not match its type or constraints: " + ignored);
                }
                collection.fields.push_back(std::move(field));
            }
        }
        if (const auto* indexes = body.getProperty("indexes", {}).getDynamicObject()) {
            for (const auto& item : indexes->getProperties()) {
                IndexSpec index;
                index.name = item.name.toString().toStdString();
                const auto where = "Index \"" + collection.name + "." + index.name + "\"";
                if (!ValidName(index.name)) return Fail(error, "Invalid index name " + where + ".");
                const auto* names = item.value.getProperty("fields", {}).getArray();
                if (!names || names->isEmpty()) return Fail(error, where + " needs a non-empty fields list.");
                for (const auto& name : *names) {
                    index.fields.push_back(name.toString().toStdString());
                    if (!collection.Field(index.fields.back()))
                        return Fail(error, where + " names unknown field \"" + index.fields.back() + "\".");
                    if (collection.Field(index.fields.back())->type == FieldType::Binary)
                        return Fail(error, where + " cannot index a binary field.");
                }
                if (const auto* directions = item.value.getProperty("directions", {}).getArray()) {
                    if (directions->size() != names->size()) return Fail(error, where + " directions must match fields.");
                    for (const auto& direction : *directions) {
                        const auto text = direction.toString();
                        if (text != "asc" && text != "desc") return Fail(error, where + " directions are \"asc\" or \"desc\".");
                        index.descending.push_back(text == "desc");
                    }
                }
                index.unique = static_cast<bool>(item.value.getProperty("unique", false));
                collection.indexes.push_back(std::move(index));
            }
        }
        schema.collections.push_back(std::move(collection));
    }
    for (const auto& collection : schema.collections)
        for (const auto& field : collection.fields)
            if (!field.references.empty() && !schema.Collection(field.references))
                return Fail(error, "Field \"" + collection.name + "." + field.name + "\" references unknown collection \"" +
                                       field.references + "\".");
    return true;
}

bool ParseSchemaText(const juce::String& text, DatabaseSchema& schema, std::string& error)
{
    juce::var parsed;
    const auto result = juce::JSON::parse(text, parsed);
    if (result.failed()) return Fail(error, "Schema is not valid JSON: " + result.getErrorMessage().toStdString());
    return ParseSchema(parsed, schema, error);
}

juce::var SchemaToJson(const DatabaseSchema& schema)
{
    auto* root = new juce::DynamicObject();
    root->setProperty("format", 1);
    root->setProperty("name", juce::String(schema.name));
    root->setProperty("scope", schema.scope == Scope::authored ? "authored" : schema.scope == Scope::runtime ? "runtime" : "application");
    root->setProperty("version", static_cast<juce::int64>(schema.version));
    auto* collections = new juce::DynamicObject();
    for (const auto& collection : schema.collections) {
        auto* body = new juce::DynamicObject();
        if (collection.allowBinary) body->setProperty("binary", true);
        auto* fields = new juce::DynamicObject();
        for (const auto& field : collection.fields) {
            auto* item = new juce::DynamicObject();
            item->setProperty("type", TypeName(field.type));
            if (field.required) item->setProperty("required", true);
            if (field.nullable) item->setProperty("nullable", true);
            if (!field.defaultValue.isVoid()) item->setProperty("default", field.defaultValue);
            if (field.minimum) item->setProperty("min", *field.minimum);
            if (field.maximum) item->setProperty("max", *field.maximum);
            if (field.maxLength) item->setProperty("maxLength", *field.maxLength);
            if (!field.allowed.empty()) {
                juce::Array<juce::var> values;
                for (const auto& value : field.allowed) values.add(value);
                item->setProperty("enum", values);
            }
            if (!field.references.empty()) item->setProperty("references", juce::String(field.references));
            fields->setProperty(juce::Identifier(juce::String(field.name)), juce::var(item));
        }
        body->setProperty("fields", juce::var(fields));
        auto* indexes = new juce::DynamicObject();
        for (const auto& index : collection.indexes) {
            auto* item = new juce::DynamicObject();
            juce::Array<juce::var> names;
            for (const auto& name : index.fields) names.add(juce::String(name));
            item->setProperty("fields", names);
            if (!index.descending.empty()) {
                juce::Array<juce::var> directions;
                for (const bool down : index.descending) directions.add(down ? "desc" : "asc");
                item->setProperty("directions", directions);
            }
            if (index.unique) item->setProperty("unique", true);
            indexes->setProperty(juce::Identifier(juce::String(index.name)), juce::var(item));
        }
        body->setProperty("indexes", juce::var(indexes));
        collections->setProperty(juce::Identifier(juce::String(collection.name)), juce::var(body));
    }
    root->setProperty("collections", juce::var(collections));
    return juce::var(root);
}

NamespaceId NamespaceOf(const DatabaseSchema& schema) { return {"game." + schema.name}; }

namespace
{
void AddCollections(const DatabaseSchema& schema, SessionSchema& out)
{
    for (const auto& collection : schema.collections) {
        CollectionSchema native;
        native.version = {schema.version};
        for (const auto& field : collection.fields) {
            FieldDefinition definition;
            definition.type = field.type;
            // A field every stored record carries (required, nullable - stored as null when unset - or defaulted) is "required"
            // natively, so indexes over it cover every record and queries on it can seek instead of scanning.
            definition.required = field.required || (field.nullable && !collection.UniqueNullable(field.name)) || !field.defaultValue.isVoid();
            definition.nullable = field.nullable;
            native.fields.emplace(FieldId{field.name}, definition);
        }
        for (const auto& index : collection.indexes) {
            IndexDefinition definition;
            for (const auto& name : index.fields) definition.fields.push_back({name});
            definition.unique = index.unique;
            for (const bool down : index.descending)
                definition.directions.push_back(down ? SortDirection::Descending : SortDirection::Ascending);
            native.indexes.emplace(IndexId{index.name}, std::move(definition));
        }
        out.emplace(CollectionKey{NamespaceOf(schema), {collection.name}}, std::move(native));
    }
}
} // namespace

SessionSchema ToSessionSchema(const DatabaseSchema& schema)
{
    SessionSchema out;
    AddCollections(schema, out);
    return out;
}

SessionSchema ToSessionSchema(const std::vector<DatabaseSchema>& schemas)
{
    SessionSchema out;
    for (const auto& schema : schemas) AddCollections(schema, out);
    return out;
}

bool ToFieldValue(const FieldSpec& spec, const juce::var& value, FieldValue& out, std::string& error)
{
    const auto where = "\"" + spec.name + "\"";
    if (value.isVoid() || value.isUndefined()) return Fail(error, where + " has no value.");
    if (value.isObject() || value.isArray()) return Fail(error, where + " must be a scalar value.");
    switch (spec.type) {
        case FieldType::Boolean:
            if (!value.isBool()) return Fail(error, where + " must be true or false.");
            out = static_cast<bool>(value);
            break;
        case FieldType::Integer: {
            if (!IsInteger(value)) return Fail(error, where + " must be an integer.");
            const auto number = static_cast<std::int64_t>(static_cast<juce::int64>(value));
            if (spec.minimum && number < *spec.minimum) return Fail(error, where + " is below its minimum.");
            if (spec.maximum && number > *spec.maximum) return Fail(error, where + " is above its maximum.");
            out = number;
            break;
        }
        case FieldType::Real: {
            if (!(value.isDouble() || value.isInt() || value.isInt64())) return Fail(error, where + " must be a number.");
            const double number = value;
            if (!std::isfinite(number)) return Fail(error, where + " must be finite.");
            if (spec.minimum && number < *spec.minimum) return Fail(error, where + " is below its minimum.");
            if (spec.maximum && number > *spec.maximum) return Fail(error, where + " is above its maximum.");
            out = number;
            break;
        }
        case FieldType::String: {
            if (!value.isString()) return Fail(error, where + " must be text.");
            const auto text = value.toString().toStdString();
            if (spec.maxLength && static_cast<int>(text.size()) > *spec.maxLength) return Fail(error, where + " is too long.");
            out = text;
            break;
        }
        case FieldType::Binary: {
            if (!value.isString()) return Fail(error, where + " must be base64 text.");
            juce::MemoryOutputStream bytes;
            if (!juce::Base64::convertFromBase64(bytes, value.toString())) return Fail(error, where + " is not valid base64.");
            if (spec.maxLength && static_cast<int>(bytes.getDataSize()) > *spec.maxLength) return Fail(error, where + " is too long.");
            const auto* begin = static_cast<const std::uint8_t*>(bytes.getData());
            out = Binary(begin, begin + bytes.getDataSize());
            break;
        }
    }
    if (!spec.allowed.empty()) {
        const auto matches = std::any_of(spec.allowed.begin(), spec.allowed.end(), [&](const juce::var& allowed) {
            if (spec.type == FieldType::Real || spec.type == FieldType::Integer)
                return (allowed.isDouble() || allowed.isInt() || allowed.isInt64()) && static_cast<double>(allowed) == static_cast<double>(value);
            return allowed == value;
        });
        if (!matches) return Fail(error, where + " is not one of the allowed values.");
    }
    return true;
}

juce::var FromFieldValue(const FieldValue& value)
{
    return std::visit([](const auto& item) -> juce::var {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, Null>) return juce::var();
        else if constexpr (std::is_same_v<T, bool>) return juce::var(item);
        else if constexpr (std::is_same_v<T, std::int64_t>) return juce::var(static_cast<juce::int64>(item));
        else if constexpr (std::is_same_v<T, double>) return juce::var(item);
        else if constexpr (std::is_same_v<T, std::string>) return juce::var(juce::String::fromUTF8(item.data(), static_cast<int>(item.size())));
        else return juce::var(juce::Base64::toBase64(item.data(), item.size()));
    }, value);
}

bool NormalizeRecord(const CollectionSpec& collection, const juce::var& fields, RecordData& data, std::string& error)
{
    data = {};
    const auto* object = fields.getDynamicObject();
    if (!object) return Fail(error, "Record fields must be a JSON object.");
    for (const auto& item : object->getProperties()) {
        if (!collection.Field(item.name.toString().toStdString()))
            return Fail(error, "Unknown field \"" + item.name.toString().toStdString() + "\" in collection \"" + collection.name + "\".");
    }
    for (const auto& field : collection.fields) {
        juce::var supplied;
        bool present = object->hasProperty(juce::Identifier(juce::String(field.name)));
        if (present) supplied = object->getProperty(juce::Identifier(juce::String(field.name)));
        if (!present && !field.defaultValue.isVoid()) {
            supplied = field.defaultValue;
            present = true;
        }
        if (!present) {
            if (field.required) return Fail(error, "Field \"" + field.name + "\" is required in collection \"" + collection.name + "\".");
            if (field.nullable && !collection.UniqueNullable(field.name)) data.fields[FieldId{field.name}] = Null{};
            continue;
        }
        if (supplied.isVoid()) {
            // JSON null.
            if (!field.nullable) return Fail(error, "Field \"" + field.name + "\" cannot be null.");
            if (!collection.UniqueNullable(field.name)) data.fields[FieldId{field.name}] = Null{};
            continue;
        }
        FieldValue converted;
        if (!ToFieldValue(field, supplied, converted, error)) return false;
        data.fields[FieldId{field.name}] = std::move(converted);
    }
    return true;
}

juce::var RecordToJson(const CollectionSpec& collection, const Record& record)
{
    auto* fields = new juce::DynamicObject();
    for (const auto& [name, value] : record.data.fields)
        fields->setProperty(juce::Identifier(juce::String(name.value)), FromFieldValue(value));
    auto* out = new juce::DynamicObject();
    out->setProperty("id", juce::String(record.id.value));
    out->setProperty("version", static_cast<juce::int64>(record.version.value));
    out->setProperty("fields", juce::var(fields));
    if (record.data.binary) out->setProperty("binary", juce::Base64::toBase64(record.data.binary->data(), record.data.binary->size()));
    juce::ignoreUnused(collection);
    return juce::var(out);
}
} // namespace ce::gamedata
