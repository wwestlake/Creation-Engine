#include "engine/application_store.h"

namespace ce::persistence
{
namespace
{
const FieldId collectionField{"collection"};
const FieldId idField{"id"};
const IndexId byCollection{"by_collection"};
constexpr const char* reservedNamespace = "engine.application";

OperationError Invalid(std::string message) { return {ErrorCode::InvalidArgument, std::move(message)}; }
OperationError Closed() { return {ErrorCode::SessionClosed, "The application store is closed."}; }

// Length-prefixed so no (collection, id) pair can collide with another.
RecordId DocumentRecordId(const std::string& collection, const std::string& id)
{
    return {std::to_string(collection.size()) + ":" + collection + ":" + id};
}

RecordKey DocumentKey(const std::string& collection, const std::string& id)
{
    return {ApplicationStore::DocumentCollection(), DocumentRecordId(collection, id)};
}

const std::string* Text(const Record& record, const FieldId& field)
{
    const auto found = record.data.fields.find(field);
    return found == record.data.fields.end() ? nullptr : std::get_if<std::string>(&found->second);
}
} // namespace

const CollectionKey& ApplicationStore::DocumentCollection()
{
    static const CollectionKey key{{reservedNamespace}, {"documents"}};
    return key;
}

bool ApplicationStore::ValidName(const std::string& name)
{
    if (name.empty() || name.size() > maximumNameBytes) return false;
    for (const unsigned char character : name)
        if (character < 0x20 || character == 0x7f) return false;
    return true;
}

ApplicationStore::ApplicationStore(std::shared_ptr<StorageProvider> provider, std::unique_ptr<Session> session, std::string applicationId)
    : provider_(std::move(provider)), session_(std::move(session)), applicationId_(std::move(applicationId)) {}

ApplicationStore::~ApplicationStore()
{
    if (session_) (void)session_->Close();
}

Result<std::unique_ptr<ApplicationStore>> ApplicationStore::Open(std::shared_ptr<StorageProvider> provider, ApplicationStoreOptions options)
{
    if (!provider) return Invalid("The application store needs a storage provider.");
    if (!ValidName(options.applicationId)) return Invalid("The application store needs a valid application id.");
    SessionSchema schema = std::move(options.gameSchema);
    for (const auto& [key, collection] : schema)
        if (key.nameSpace.value == reservedNamespace) return Invalid("The namespace \"engine.application\" is reserved for application documents.");
    CollectionSchema documents;
    documents.version = {1};
    documents.fields = {{collectionField, {FieldType::String}}, {idField, {FieldType::String}}};
    documents.indexes = {{byCollection, {{collectionField, idField}, true}}};
    schema.emplace(DocumentCollection(), std::move(documents));

    OpenSessionRequest request{{"application:" + options.applicationId}, std::move(schema), {Capability::AtomicTransactions, Capability::SecondaryIndexes}};
    if (options.durable) request.requiredCapabilities.insert(Capability::DurablePersistence);
    request.policy.journalRevisions = 256;
    auto session = provider->OpenSession(request);
    if (!session) return session.Error();
    return std::unique_ptr<ApplicationStore>(new ApplicationStore(std::move(provider), std::move(session).Value(), std::move(options.applicationId)));
}

Result<std::optional<ApplicationDocument>> ApplicationStore::Get(const std::string& collection, const std::string& id) const
{
    if (!session_) return Closed();
    if (!ValidName(collection) || !ValidName(id)) return Invalid("Invalid application document collection or id.");
    auto record = session_->Get(DocumentKey(collection, id));
    if (!record) return record.Error();
    if (!record.Value()) return std::optional<ApplicationDocument>{};
    const auto& found = *record.Value();
    ApplicationDocument document{collection, id, {}, found.version};
    if (found.data.binary) document.text.assign(found.data.binary->begin(), found.data.binary->end());
    return std::optional<ApplicationDocument>{std::move(document)};
}

Result<RecordVersion> ApplicationStore::Put(const std::string& collection, const std::string& id, const std::string& text,
                                            std::optional<RecordVersion> expected)
{
    if (!session_) return Closed();
    if (!ValidName(collection) || !ValidName(id)) return Invalid("Invalid application document collection or id.");
    if (text.size() > maximumTextBytes) return OperationError{ErrorCode::ResourceLimit, "The application document is too large."};
    const auto key = DocumentKey(collection, id);
    auto current = session_->Get(key);
    if (!current) return current.Error();
    const bool exists = current.Value().has_value();
    if (expected) {
        const auto stored = exists ? current.Value()->version : RecordVersion{0};
        if (stored != *expected) return OperationError{ErrorCode::VersionConflict, "The application document changed since it was read."};
    }
    RecordData data;
    data.schemaVersion = {1};
    data.fields = {{collectionField, collection}, {idField, id}};
    data.binary = Binary(text.begin(), text.end());
    Mutation mutation{exists ? MutationKind::Replace : MutationKind::Create, key, std::move(data)};
    if (exists) mutation.expectedVersion = current.Value()->version;
    auto committed = session_->Commit({{std::move(mutation)}});
    if (!committed) return committed.Error();
    auto written = session_->Get(key);
    if (!written) return written.Error();
    return written.Value() ? written.Value()->version : RecordVersion{};
}

Status ApplicationStore::Erase(const std::string& collection, const std::string& id)
{
    if (!session_) return Closed();
    if (!ValidName(collection) || !ValidName(id)) return Invalid("Invalid application document collection or id.");
    const auto key = DocumentKey(collection, id);
    auto current = session_->Get(key);
    if (!current) return current.Error();
    if (!current.Value()) return std::monostate{};
    Mutation mutation{MutationKind::Erase, key, std::nullopt, current.Value()->version};
    auto committed = session_->Commit({{std::move(mutation)}});
    if (!committed) return committed.Error();
    return std::monostate{};
}

Result<std::vector<std::string>> ApplicationStore::List(const std::string& collection, const std::string& after, std::size_t limit) const
{
    if (!session_) return Closed();
    if (!ValidName(collection) || (!after.empty() && !ValidName(after))) return Invalid("Invalid application document collection.");
    if (limit == 0 || limit > maximumListPage) return Invalid("List between 1 and 1000 application documents at a time.");
    QueryDescription query;
    query.collection = DocumentCollection();
    query.index = byCollection;
    query.prefix = {collection};
    if (!after.empty()) query.lower = QueryBound{after, false};
    query.limit = limit;
    auto page = session_->Query(query);
    if (!page) return page.Error();
    std::vector<std::string> ids;
    for (const auto& record : page.Value().records)
        if (const auto* id = Text(record, idField)) ids.push_back(*id);
    return ids;
}

Status ApplicationStore::Close()
{
    if (!session_) return std::monostate{};
    auto closed = session_->Close();
    session_.reset();
    return closed;
}
} // namespace ce::persistence
