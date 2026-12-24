#include "Economy/TokenLedger.h"

#include <algorithm>
#include <limits>

namespace ce::economy
{
namespace
{
constexpr Tokens kMax = std::numeric_limits<Tokens>::max();

bool ValidText(const std::string& text, std::size_t maxLength, bool allowEmpty) noexcept
{
    if (text.empty()) return allowEmpty;
    if (text.size() > maxLength) return false;
    for (const unsigned char c : text)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':' || c == '{' || c == '}'))
            return false;
    return true;
}

bool MulAdd(Tokens base, Tokens factor, Tokens add, Tokens& out) noexcept // base * factor + add, all >= 0
{
    if (base < 0 || factor < 0 || add < 0) return false;
    if (factor != 0 && base > kMax / factor) return false;
    const Tokens product = base * factor;
    if (product > kMax - add) return false;
    out = product + add;
    return true;
}

bool ParseTokens(const juce::var& value, Tokens& out) // a non-negative integer stored as decimal text (or a small integer)
{
    if (value.isString()) {
        const auto text = value.toString();
        if (text.isEmpty() || text.length() > 19 || !text.containsOnly("0123456789")) return false;
        Tokens result = 0;
        for (const auto c : text.toStdString()) {
            if (result > (kMax - (c - '0')) / 10) return false;
            result = result * 10 + (c - '0');
        }
        out = result;
        return true;
    }
    if (value.isInt() || value.isInt64()) {
        const Tokens v = static_cast<Tokens>(static_cast<juce::int64>(value));
        if (v < 0) return false;
        out = v;
        return true;
    }
    return false;
}

juce::var TokensVar(Tokens value) { return juce::String(static_cast<juce::int64>(value)); }

std::string Str(const juce::var& v) { return v.toString().toStdString(); }
} // namespace

const char* ResultName(Result result) noexcept
{
    switch (result) {
    case Result::ok: return "ok";
    case Result::invalidId: return "invalid_id";
    case Result::invalidAmount: return "invalid_amount";
    case Result::unknownAccount: return "unknown_account";
    case Result::accountExists: return "account_exists";
    case Result::sameAccount: return "same_account";
    case Result::insufficient: return "insufficient";
    case Result::overflow: return "overflow";
    case Result::frozen: return "frozen";
    case Result::notEmpty: return "not_empty";
    case Result::limit: return "limit";
    }
    return "unknown";
}

bool TokenLedger::ValidId(const std::string& id) noexcept { return ValidText(id, maxIdLength, false); }
bool TokenLedger::ValidTransaction(const std::string& id) noexcept { return ValidText(id, maxTransactionLength, true); }

bool TokenLedger::Add(Tokens a, Tokens b, Tokens& out) noexcept
{
    if (a < 0 || b < 0 || a > kMax - b) return false;
    out = a + b;
    return true;
}

void TokenLedger::SetLimits(const LedgerLimits& limits)
{
    limits_ = limits;
    while (journal_.size() > limits_.journalEntries) journal_.pop_front();
    while (replayOrder_.size() > limits_.replayWindow) { replayMap_.erase(replayOrder_.front()); replayOrder_.pop_front(); }
}

void TokenLedger::Touch(const std::string& id, Account& account)
{
    account.revision = ++revisionCounter_;
    dirty_.insert(id);
    dirtyShards_.insert(ShardOf(id));
    metaDirty_ = true;
}

// ---- Accounts ----

Result TokenLedger::Open(const std::string& account, const std::string& owner)
{
    if (!ValidId(account) || !ValidText(owner, maxIdLength, true)) return Result::invalidId;
    if (accounts_.count(account)) return Result::accountExists;
    if (accounts_.size() >= limits_.maxAccounts) return Result::limit;
    if (!owner.empty()) {
        const auto found = byOwner_.find(owner);
        if (found != byOwner_.end() && found->second.size() >= limits_.maxAccountsPerOwner) return Result::limit;
        byOwner_[owner].insert(account);
    }
    auto& created = accounts_[account];
    created.owner = owner;
    shardIndex_[ShardOf(account)].insert(account);
    Touch(account, created);
    return Result::ok;
}

Result TokenLedger::Close(const std::string& account)
{
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) return Result::unknownAccount;
    if (found->second.balance != 0) return Result::notEmpty;
    RemoveAccount(account);
    metaDirty_ = true;
    return Result::ok;
}

Result TokenLedger::SetFrozen(const std::string& account, bool frozen)
{
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) return Result::unknownAccount;
    if (found->second.frozen != frozen) { found->second.frozen = frozen; Touch(account, found->second); }
    return Result::ok;
}

bool TokenLedger::Balance(const std::string& account, Tokens& out) const
{
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) return false;
    out = found->second.balance;
    return true;
}

Tokens TokenLedger::BalanceOr(const std::string& account, Tokens fallback) const
{
    Tokens value = 0;
    return Balance(account, value) ? value : fallback;
}

std::string TokenLedger::Owner(const std::string& account) const
{
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? std::string() : found->second.owner;
}

bool TokenLedger::Frozen(const std::string& account) const
{
    const auto found = accounts_.find(account);
    return found != accounts_.end() && found->second.frozen;
}

std::vector<std::string> TokenLedger::AccountsOf(const std::string& owner) const
{
    const auto found = byOwner_.find(owner);
    return found == byOwner_.end() ? std::vector<std::string>{} : std::vector<std::string>(found->second.begin(), found->second.end());
}

std::uint64_t TokenLedger::Revision(const std::string& account) const
{
    const auto found = accounts_.find(account);
    return found == accounts_.end() ? 0 : found->second.revision;
}

// ---- Replay window and journal ----

bool TokenLedger::Replayed(const std::string& transaction, Outcome& outcome) const
{
    if (transaction.empty()) return false;
    const auto found = replayMap_.find(transaction);
    if (found == replayMap_.end()) return false;
    outcome = {Result::ok, true, found->second};
    return true;
}

void TokenLedger::Remember(const std::string& transaction, std::uint64_t sequence)
{
    if (transaction.empty() || limits_.replayWindow == 0) return;
    if (replayMap_.emplace(transaction, sequence).second) replayOrder_.push_back(transaction);
    while (replayOrder_.size() > limits_.replayWindow) { replayMap_.erase(replayOrder_.front()); replayOrder_.pop_front(); }
}

void TokenLedger::Record(JournalEntry::Kind kind, const std::string& from, const std::string& to, Tokens amount,
                         const std::string& transaction, const std::string& reason)
{
    journal_.push_back({++sequence_, kind, from, to, amount, transaction, reason});
    while (journal_.size() > limits_.journalEntries) journal_.pop_front();
    metaDirty_ = true;
}

std::vector<JournalEntry> TokenLedger::Recent(std::size_t count) const
{
    const auto n = std::min(count, journal_.size());
    return std::vector<JournalEntry>(journal_.end() - static_cast<std::ptrdiff_t>(n), journal_.end());
}

juce::var TokenLedger::JournalJson(const std::vector<JournalEntry>& entries)
{
    juce::Array<juce::var> out;
    for (const auto& e : entries) {
        auto* object = new juce::DynamicObject();
        object->setProperty("seq", static_cast<juce::int64>(e.sequence));
        object->setProperty("kind", e.kind == JournalEntry::Kind::transfer ? "transfer" : e.kind == JournalEntry::Kind::mint ? "mint" : "burn");
        object->setProperty("from", juce::String(e.from));
        object->setProperty("to", juce::String(e.to));
        object->setProperty("amount", static_cast<juce::int64>(e.amount));
        object->setProperty("txn", juce::String(e.transaction));
        object->setProperty("reason", juce::String(e.reason));
        out.add(juce::var(object));
    }
    return out;
}

// ---- Operations ----

Outcome TokenLedger::Transfer(const std::string& from, const std::string& to, Tokens amount, const std::string& transaction, const std::string& reason)
{
    return TransferMany({{from, to, amount}}, transaction, reason);
}

Outcome TokenLedger::TransferMany(const std::vector<Leg>& legs, const std::string& transaction, const std::string& reason)
{
    if (!ValidTransaction(transaction) || reason.size() > maxReasonLength) return {Result::invalidId};
    Outcome replay;
    if (Replayed(transaction, replay)) return replay;
    if (legs.empty() || legs.size() > limits_.maxLegs) return {Result::limit};

    // Stage every balance the batch touches, so each leg sees what the earlier legs left and nothing is applied on failure.
    std::map<std::string, Tokens> staged;
    for (const auto& leg : legs) {
        if (!ValidId(leg.from) || !ValidId(leg.to)) return {Result::invalidId};
        if (leg.amount <= 0) return {Result::invalidAmount};
        if (leg.from == leg.to) return {Result::sameAccount};
        const auto from = accounts_.find(leg.from);
        const auto to = accounts_.find(leg.to);
        if (from == accounts_.end() || to == accounts_.end()) return {Result::unknownAccount};
        if (from->second.frozen || to->second.frozen) return {Result::frozen};
        const auto source = staged.emplace(leg.from, from->second.balance).first;
        const auto target = staged.emplace(leg.to, to->second.balance).first;
        if (source->second < leg.amount) return {Result::insufficient};
        source->second -= leg.amount;
        Tokens sum = 0;
        if (!Add(target->second, leg.amount, sum)) return {Result::overflow};
        target->second = sum;
    }
    for (const auto& [id, balance] : staged) {
        auto& account = accounts_[id];
        if (account.balance != balance) { account.balance = balance; Touch(id, account); }
    }
    for (const auto& leg : legs) Record(JournalEntry::Kind::transfer, leg.from, leg.to, leg.amount, transaction, reason);
    Remember(transaction, sequence_);
    return {Result::ok, false, sequence_};
}

Outcome TokenLedger::Mint(const std::string& to, Tokens amount, const std::string& transaction, const std::string& reason)
{
    if (!ValidId(to) || !ValidTransaction(transaction) || reason.size() > maxReasonLength) return {Result::invalidId};
    Outcome replay;
    if (Replayed(transaction, replay)) return replay;
    if (amount <= 0) return {Result::invalidAmount};
    const auto found = accounts_.find(to);
    if (found == accounts_.end()) return {Result::unknownAccount};
    if (found->second.frozen) return {Result::frozen};
    Tokens balance = 0, minted = 0;
    if (!Add(found->second.balance, amount, balance) || !Add(minted_, amount, minted)) return {Result::overflow};
    found->second.balance = balance;
    minted_ = minted;
    Touch(to, found->second);
    Record(JournalEntry::Kind::mint, {}, to, amount, transaction, reason);
    Remember(transaction, sequence_);
    return {Result::ok, false, sequence_};
}

Outcome TokenLedger::Burn(const std::string& from, Tokens amount, const std::string& transaction, const std::string& reason)
{
    if (!ValidId(from) || !ValidTransaction(transaction) || reason.size() > maxReasonLength) return {Result::invalidId};
    Outcome replay;
    if (Replayed(transaction, replay)) return replay;
    if (amount <= 0) return {Result::invalidAmount};
    const auto found = accounts_.find(from);
    if (found == accounts_.end()) return {Result::unknownAccount};
    if (found->second.frozen) return {Result::frozen};
    if (found->second.balance < amount) return {Result::insufficient};
    Tokens burned = 0;
    if (!Add(burned_, amount, burned)) return {Result::overflow};
    found->second.balance -= amount;
    burned_ = burned;
    Touch(from, found->second);
    Record(JournalEntry::Kind::burn, from, {}, amount, transaction, reason);
    Remember(transaction, sequence_);
    return {Result::ok, false, sequence_};
}

bool TokenLedger::Audit(juce::String* why) const
{
    Tokens sum = 0;
    for (const auto& [id, account] : accounts_) {
        if (account.balance < 0) { if (why) *why = "negative balance in " + juce::String(id); return false; }
        if (!Add(sum, account.balance, sum)) { if (why) *why = "balances overflow"; return false; }
    }
    if (burned_ > minted_ || sum != minted_ - burned_) {
        if (why) *why = "balances sum to " + juce::String(static_cast<juce::int64>(sum)) + " but minted - burned is "
                        + juce::String(static_cast<juce::int64>(minted_ - burned_));
        return false;
    }
    return true;
}

// ---- Persistence and replication ----

juce::var TokenLedger::AccountDocument(const std::string& account) const
{
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) return {};
    auto* object = new juce::DynamicObject();
    object->setProperty("owner", juce::String(found->second.owner));
    object->setProperty("balance", TokensVar(found->second.balance));
    object->setProperty("frozen", found->second.frozen);
    return juce::var(object);
}

juce::var TokenLedger::MetaDocument() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("minted", TokensVar(minted_));
    object->setProperty("burned", TokensVar(burned_));
    object->setProperty("sequence", juce::String(static_cast<juce::int64>(sequence_)));
    juce::Array<juce::var> replay;
    for (const auto& id : replayOrder_) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("t", juce::String(id));
        entry->setProperty("s", juce::String(static_cast<juce::int64>(replayMap_.at(id))));
        replay.add(juce::var(entry));
    }
    object->setProperty("replay", replay);
    juce::Array<juce::var> journal;
    for (const auto& e : journal_) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("s", juce::String(static_cast<juce::int64>(e.sequence)));
        entry->setProperty("k", static_cast<int>(e.kind));
        entry->setProperty("f", juce::String(e.from));
        entry->setProperty("o", juce::String(e.to));
        entry->setProperty("a", TokensVar(e.amount));
        entry->setProperty("t", juce::String(e.transaction));
        entry->setProperty("r", juce::String(e.reason));
        journal.add(juce::var(entry));
    }
    object->setProperty("journal", journal);
    return juce::var(object);
}

std::set<std::string> TokenLedger::TakeDirty()
{
    std::set<std::string> out;
    out.swap(dirty_);
    return out;
}

int TokenLedger::ShardOf(const std::string& account) noexcept
{
    std::uint32_t hash = 2166136261u; // FNV-1a: stable across runs and machines, unlike std::hash
    for (const unsigned char c : account) { hash ^= c; hash *= 16777619u; }
    return static_cast<int>(hash % static_cast<std::uint32_t>(shardCount));
}

std::set<int> TokenLedger::TakeDirtyShards()
{
    std::set<int> out;
    out.swap(dirtyShards_);
    return out;
}

juce::var TokenLedger::ShardDocument(int shard) const
{
    const auto index = shardIndex_.find(shard);
    if (index == shardIndex_.end() || index->second.empty()) return {};
    auto* accounts = new juce::DynamicObject();
    for (const auto& id : index->second) accounts->setProperty(juce::Identifier(juce::String(id)), AccountDocument(id));
    auto* object = new juce::DynamicObject();
    object->setProperty("accounts", juce::var(accounts));
    return juce::var(object);
}

bool TokenLedger::LoadShardDocument(int shard, const juce::var& document, juce::String& error)
{
    const auto* object = document.getProperty("accounts", {}).getDynamicObject();
    if (object == nullptr) { error = "ledger shard has no accounts object"; return false; }
    for (const auto& property : object->getProperties()) {
        const auto id = property.name.toString().toStdString();
        if (ShardOf(id) != shard) { error = "account " + property.name.toString() + " is in the wrong shard"; return false; }
        if (!ApplyAccountDocument(id, property.value, error)) return false;
    }
    return true;
}

namespace
{
bool ReadAccount(const juce::var& document, std::string& owner, Tokens& balance, bool& frozen, juce::String& error)
{
    if (!document.isObject()) { error = "account document is not an object"; return false; }
    if (!ParseTokens(document.getProperty("balance", {}), balance)) { error = "account balance is not a non-negative integer"; return false; }
    owner = Str(document.getProperty("owner", {}));
    if (!ValidText(owner, TokenLedger::maxIdLength, true)) { error = "account owner is invalid"; return false; }
    frozen = static_cast<bool>(document.getProperty("frozen", false));
    return true;
}
} // namespace

bool TokenLedger::ApplyAccountDocument(const std::string& account, const juce::var& document, juce::String& error)
{
    if (!ValidId(account)) { error = "account id is invalid"; return false; }
    if (document.isVoid()) { RemoveAccount(account); return true; }
    std::string owner;
    Tokens balance = 0;
    bool frozen = false;
    if (!ReadAccount(document, owner, balance, frozen, error)) return false;
    const auto existing = accounts_.find(account);
    if (existing == accounts_.end() && accounts_.size() >= limits_.maxAccounts) { error = "too many accounts"; return false; }
    if (existing != accounts_.end() && existing->second.owner != owner) {
        auto& old = byOwner_[existing->second.owner];
        old.erase(account);
        if (old.empty()) byOwner_.erase(existing->second.owner);
    }
    auto& target = accounts_[account];
    target.owner = owner;
    target.balance = balance;
    target.frozen = frozen;
    target.revision = ++revisionCounter_;
    if (!owner.empty()) byOwner_[owner].insert(account);
    shardIndex_[ShardOf(account)].insert(account);
    dirty_.insert(account);
    dirtyShards_.insert(ShardOf(account));
    return true;
}

bool TokenLedger::LoadAccountDocument(const std::string& account, const juce::var& document, juce::String& error)
{
    const bool ok = ApplyAccountDocument(account, document, error);
    return ok;
}

bool TokenLedger::LoadMetaDocument(const juce::var& document, juce::String& error)
{
    if (!document.isObject()) { error = "ledger meta is not an object"; return false; }
    Tokens minted = 0, burned = 0, sequence = 0;
    if (!ParseTokens(document.getProperty("minted", {}), minted) || !ParseTokens(document.getProperty("burned", {}), burned)
        || !ParseTokens(document.getProperty("sequence", {}), sequence)) { error = "ledger totals are invalid"; return false; }
    std::deque<JournalEntry> journal;
    std::deque<std::string> order;
    std::map<std::string, std::uint64_t> map;
    if (const auto* replay = document.getProperty("replay", {}).getArray()) {
        for (const auto& entry : *replay) {
            Tokens s = 0;
            const auto id = Str(entry.getProperty("t", {}));
            if (!ValidTransaction(id) || id.empty() || !ParseTokens(entry.getProperty("s", {}), s)) { error = "ledger replay window is invalid"; return false; }
            if (map.emplace(id, static_cast<std::uint64_t>(s)).second) order.push_back(id);
        }
    }
    if (const auto* list = document.getProperty("journal", {}).getArray()) {
        for (const auto& entry : *list) {
            Tokens s = 0, a = 0;
            const int kind = static_cast<int>(entry.getProperty("k", -1));
            if (kind < 0 || kind > 2 || !ParseTokens(entry.getProperty("s", {}), s) || !ParseTokens(entry.getProperty("a", {}), a)) { error = "ledger journal is invalid"; return false; }
            journal.push_back({static_cast<std::uint64_t>(s), static_cast<JournalEntry::Kind>(kind), Str(entry.getProperty("f", {})),
                               Str(entry.getProperty("o", {})), a, Str(entry.getProperty("t", {})), Str(entry.getProperty("r", {}))});
        }
    }
    minted_ = minted;
    burned_ = burned;
    sequence_ = static_cast<std::uint64_t>(sequence);
    journal_ = std::move(journal);
    replayOrder_ = std::move(order);
    replayMap_ = std::move(map);
    SetLimits(limits_); // trims to this server's current limits
    return true;
}

void TokenLedger::FinishLoad()
{
    consistent_ = Audit();
    dirty_.clear();
    dirtyShards_.clear();
    metaDirty_ = false;
}

void TokenLedger::RemoveAccount(const std::string& account)
{
    const auto found = accounts_.find(account);
    if (found == accounts_.end()) return;
    if (!found->second.owner.empty()) {
        auto& set = byOwner_[found->second.owner];
        set.erase(account);
        if (set.empty()) byOwner_.erase(found->second.owner);
    }
    accounts_.erase(found);
    const int shard = ShardOf(account);
    if (auto index = shardIndex_.find(shard); index != shardIndex_.end()) {
        index->second.erase(account);
        if (index->second.empty()) shardIndex_.erase(index);
    }
    dirty_.insert(account);
    dirtyShards_.insert(shard);
}

void TokenLedger::Clear()
{
    accounts_.clear();
    byOwner_.clear();
    minted_ = burned_ = 0;
    sequence_ = 0;
    journal_.clear();
    replayOrder_.clear();
    replayMap_.clear();
    dirty_.clear();
    dirtyShards_.clear();
    shardIndex_.clear();
    metaDirty_ = false;
    consistent_ = true;
}

// ---- Currency ----

bool Currency::Parse(const juce::var& definition, Currency& out, juce::String& error)
{
    Currency currency;
    currency.name_ = Str(definition.getProperty("name", {}));
    if (!TokenLedger::ValidId(currency.name_)) { error = "currency needs a name (letters, digits, _ - . : { }, at most 48)"; return false; }
    if (const auto* list = definition.getProperty("denominations", {}).getArray()) {
        std::set<Tokens> values;
        std::set<juce::String> names;
        if (list->size() > 32) { error = "too many denominations"; return false; }
        for (const auto& entry : *list) {
            Denomination d;
            d.name = Str(entry.getProperty("name", {}));
            const auto name = juce::String(d.name);
            if (d.name.empty() || d.name.size() > 24 || name.containsAnyOf(" \t\r\n,.0123456789")) { error = "denomination name is invalid"; return false; }
            const auto value = entry.getProperty("value", {});
            if (!value.isInt() && !value.isInt64()) { error = "denomination " + name + " needs an integer value"; return false; }
            d.value = static_cast<Tokens>(static_cast<juce::int64>(value));
            if (d.value <= 0) { error = "denomination " + name + " must be worth at least 1 token"; return false; }
            if (!values.insert(d.value).second || !names.insert(name.toLowerCase()).second) { error = "denominations must have distinct names and values"; return false; }
            currency.denominations_.push_back(d);
        }
        std::sort(currency.denominations_.begin(), currency.denominations_.end(), [](const auto& a, const auto& b) { return a.value > b.value; });
    }
    if (definition.hasProperty("tokensPerUnit")) {
        const auto per = definition.getProperty("tokensPerUnit", {});
        if (!per.isInt() && !per.isInt64()) { error = "tokensPerUnit must be an integer"; return false; }
        Tokens value = static_cast<Tokens>(static_cast<juce::int64>(per));
        int decimals = 0;
        for (Tokens v = value; v > 1 && v % 10 == 0; v /= 10) ++decimals;
        Tokens check = 1;
        for (int i = 0; i < decimals; ++i) check *= 10;
        if (value < 10 || check != value) { error = "tokensPerUnit must be a power of ten, 10 or more"; return false; }
        currency.tokensPerUnit_ = value;
        currency.decimals_ = decimals;
        currency.unit_ = Str(definition.getProperty("unit", {}));
    }
    if (currency.denominations_.empty() && currency.tokensPerUnit_ == 0) { error = "currency needs denominations or tokensPerUnit"; return false; }
    out = std::move(currency);
    return true;
}

bool Currency::Break(Tokens tokens, std::vector<std::pair<std::string, Tokens>>& out) const
{
    out.clear();
    if (tokens < 0 || denominations_.empty()) return false;
    Tokens remaining = tokens;
    for (const auto& d : denominations_) {
        const Tokens count = remaining / d.value;
        remaining %= d.value;
        if (count > 0) out.emplace_back(d.name, count);
    }
    if (remaining != 0) { out.clear(); return false; }
    return true;
}

bool Currency::Value(const std::vector<std::pair<std::string, Tokens>>& counts, Tokens& out) const
{
    Tokens total = 0;
    for (const auto& [name, count] : counts) {
        const auto d = std::find_if(denominations_.begin(), denominations_.end(), [&](const auto& x) { return juce::String(x.name).equalsIgnoreCase(juce::String(name)); });
        if (d == denominations_.end() || count < 0) return false;
        Tokens part = 0;
        if (!MulAdd(count, d->value, 0, part) || !(part <= kMax - total && (total += part, true))) return false;
    }
    out = total;
    return true;
}

bool Currency::Format(Tokens tokens, juce::String& out) const
{
    std::vector<std::pair<std::string, Tokens>> parts;
    if (!Break(tokens, parts)) return false;
    if (parts.empty()) { out = "0 " + juce::String(denominations_.back().name); return true; }
    juce::StringArray pieces;
    for (const auto& [name, count] : parts) pieces.add(juce::String(static_cast<juce::int64>(count)) + " " + juce::String(name));
    out = pieces.joinIntoString(", ");
    return true;
}

bool Currency::ParseText(const juce::String& text, Tokens& out) const
{
    auto words = juce::StringArray::fromTokens(text.replaceCharacter(',', ' '), " \t\r\n", "");
    words.removeEmptyStrings();
    if (words.isEmpty() || words.size() % 2 != 0) return false;
    std::vector<std::pair<std::string, Tokens>> counts;
    for (int i = 0; i < words.size(); i += 2) {
        Tokens count = 0;
        if (!ParseTokens(words[i], count)) return false;
        counts.emplace_back(words[i + 1].toStdString(), count);
    }
    return Value(counts, out);
}

bool Currency::FormatDecimal(Tokens tokens, juce::String& out) const
{
    if (!HasUnit() || tokens < 0) return false;
    const auto whole = juce::String(static_cast<juce::int64>(tokens / tokensPerUnit_));
    const auto fraction = juce::String(static_cast<juce::int64>(tokens % tokensPerUnit_)).paddedLeft('0', decimals_);
    out = whole + "." + fraction;
    return true;
}

bool Currency::ParseDecimal(const juce::String& text, Tokens& out) const
{
    if (!HasUnit()) return false;
    const auto trimmed = text.trim();
    const auto dot = trimmed.indexOfChar('.');
    const auto whole = dot < 0 ? trimmed : trimmed.substring(0, dot);
    auto fraction = dot < 0 ? juce::String() : trimmed.substring(dot + 1);
    if (whole.isEmpty() || fraction.length() > decimals_ || (dot >= 0 && fraction.isEmpty())) return false;
    fraction = fraction.paddedRight('0', decimals_);
    Tokens wholeTokens = 0, fractionTokens = 0;
    if (!ParseTokens(whole, wholeTokens) || !ParseTokens(fraction, fractionTokens)) return false;
    return MulAdd(wholeTokens, tokensPerUnit_, fractionTokens, out);
}

bool CurrencyBook::Define(const juce::var& definition, juce::String& error)
{
    Currency currency;
    if (!Currency::Parse(definition, currency, error)) return false;
    if (currencies_.size() >= 64 && !currencies_.count(currency.Name())) { error = "too many currencies"; return false; }
    currencies_[currency.Name()] = std::move(currency);
    return true;
}

const Currency* CurrencyBook::Find(const std::string& name) const
{
    const auto found = currencies_.find(name);
    return found == currencies_.end() ? nullptr : &found->second;
}
} // namespace ce::economy
