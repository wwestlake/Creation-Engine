#pragma once

// Generic integer token ledger and currency translation (docs/TOKEN_LEDGER.md; specification:
// D:\0000-VRGame\tech-research\Token-Based-Economy-Specification.md).
//
// The Engine owns exact integer accounting: named accounts holding whole-token balances, atomic transfers, and the
// separately recorded creation (mint) and removal (burn) of value. A game owns the meaning: which accounts exist, who
// may mint, what anything costs, and which denominations players see. Nothing here knows any one game.
//
//  - Every amount, balance and total is a signed 64-bit integer count of tokens. There is no floating point anywhere.
//  - A balance is never negative. Every operation is checked for overflow and applies completely or not at all.
//  - Value is conserved: the sum of all balances always equals minted minus burned (Audit()).
//  - Mint and burn are distinct operations with their own totals; a transfer can never create or destroy value.
//  - A non-empty transaction id makes an operation idempotent inside a bounded window: replaying a transaction that
//    already succeeded changes nothing and reports the original outcome.
//  - Memory is bounded: accounts, the journal and the replay window have limits; nothing else grows with activity.
//
// The server's WorldSession owns the authoritative ledger, persists it with each checkpoint (one row per changed
// account plus one meta row, committed in the same transaction as the world) and replicates each player's own accounts
// to that player. A client holds a read-only replica built from the same documents.

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ce::economy
{
using Tokens = std::int64_t;

enum class Result {
    ok,
    invalidId,       // account or transaction id empty, too long, or with characters outside [A-Za-z0-9_.:{}-]
    invalidAmount,   // zero or negative
    unknownAccount,
    accountExists,
    sameAccount,     // transfer to itself
    insufficient,    // the balance does not cover the amount
    overflow,        // a balance or total would pass the 64-bit range
    frozen,          // the account is frozen: it can neither pay nor be paid
    notEmpty,        // closing an account that still holds tokens
    limit            // an account, owner, batch or text limit
};
[[nodiscard]] const char* ResultName(Result result) noexcept;

struct Outcome {
    Result result = Result::ok;
    bool replayed = false;       // the transaction id was already applied: nothing changed, this is the original success
    std::uint64_t sequence = 0;  // sequence of the last journal entry this operation wrote (the original one when replayed)
    [[nodiscard]] bool Ok() const noexcept { return result == Result::ok; }
};

struct Leg { std::string from, to; Tokens amount = 0; };

struct JournalEntry {
    enum class Kind { transfer, mint, burn };
    std::uint64_t sequence = 0;
    Kind kind = Kind::transfer;
    std::string from, to; // mint has no `from`, burn has no `to`
    Tokens amount = 0;
    std::string transaction, reason;
};

struct LedgerLimits {
    std::size_t maxAccounts = 100000;
    std::size_t maxAccountsPerOwner = 64;
    std::size_t maxLegs = 16;          // legs in one atomic batch
    std::size_t journalEntries = 256;  // most recent entries kept (older ones are dropped, never summarised into value)
    std::size_t replayWindow = 1024;   // most recent successful transaction ids remembered
};

class TokenLedger {
public:
    static constexpr std::size_t maxIdLength = 48;     // keeps persistence row keys inside the store's limit
    static constexpr std::size_t maxTransactionLength = 48;
    static constexpr std::size_t maxReasonLength = 96;

    TokenLedger() = default;
    explicit TokenLedger(const LedgerLimits& limits) : limits_(limits) {}
    void SetLimits(const LedgerLimits& limits);
    [[nodiscard]] const LedgerLimits& Limits() const noexcept { return limits_; }

    // ---- Accounts ----
    // `owner` names who the account belongs to (a player id, or empty for a system account such as a treasury); the
    // server replicates an account to its owner. Accounts start empty: value only enters through Mint or Transfer.
    Result Open(const std::string& account, const std::string& owner = {});
    Result Close(const std::string& account);           // only when empty
    Result SetFrozen(const std::string& account, bool frozen);
    [[nodiscard]] bool Exists(const std::string& account) const { return accounts_.count(account) != 0; }
    [[nodiscard]] bool Balance(const std::string& account, Tokens& out) const;
    [[nodiscard]] Tokens BalanceOr(const std::string& account, Tokens fallback = -1) const;
    [[nodiscard]] std::string Owner(const std::string& account) const;
    [[nodiscard]] bool Frozen(const std::string& account) const;
    [[nodiscard]] std::vector<std::string> AccountsOf(const std::string& owner) const;
    [[nodiscard]] std::size_t AccountCount() const noexcept { return accounts_.size(); }
    [[nodiscard]] std::uint64_t Revision(const std::string& account) const;

    // ---- Operations (each applies completely or not at all) ----
    Outcome Transfer(const std::string& from, const std::string& to, Tokens amount, const std::string& transaction = {}, const std::string& reason = {});
    // An atomic batch (a purchase with a tax and a seller's share, a split payout): every leg is checked against the
    // balances as the earlier legs leave them, and either all apply or none do.
    Outcome TransferMany(const std::vector<Leg>& legs, const std::string& transaction = {}, const std::string& reason = {});
    // Authorised creation and removal of value, recorded apart from ordinary transfers (administrative grants, rewards,
    // fees that leave the economy). The caller (server rules or an administrator) decides who may.
    Outcome Mint(const std::string& to, Tokens amount, const std::string& transaction = {}, const std::string& reason = {});
    Outcome Burn(const std::string& from, Tokens amount, const std::string& transaction = {}, const std::string& reason = {});

    // ---- Totals and audit ----
    [[nodiscard]] Tokens Minted() const noexcept { return minted_; }
    [[nodiscard]] Tokens Burned() const noexcept { return burned_; }
    [[nodiscard]] Tokens Supply() const noexcept { return minted_ - burned_; } // what Audit() expects the balances to sum to
    [[nodiscard]] bool Audit(juce::String* why = nullptr) const; // sum of balances == minted - burned; no negative balance
    [[nodiscard]] bool Consistent() const noexcept { return consistent_; }

    // ---- Journal and replay window ----
    [[nodiscard]] std::vector<JournalEntry> Recent(std::size_t count) const; // newest last
    [[nodiscard]] std::size_t JournalSize() const noexcept { return journal_.size(); }
    [[nodiscard]] std::size_t ReplayWindowSize() const noexcept { return replayOrder_.size(); }
    [[nodiscard]] std::uint64_t Sequence() const noexcept { return sequence_; }
    [[nodiscard]] static juce::var JournalJson(const std::vector<JournalEntry>& entries);

    // ---- Persistence and replication ----
    // One document per account (void when absent) and one meta document. The server stores them in one transaction.
    [[nodiscard]] juce::var AccountDocument(const std::string& account) const;
    [[nodiscard]] juce::var MetaDocument() const;
    [[nodiscard]] std::set<std::string> TakeDirty();   // accounts changed or removed since the last call
    // The store keeps at most a few thousand rows per world, so accounts are stored in a fixed number of shard rows (an
    // account's shard is a stable hash of its id) rather than one row each. A shard document holds its accounts.
    static constexpr int shardCount = 256;
    [[nodiscard]] static int ShardOf(const std::string& account) noexcept;
    [[nodiscard]] juce::var ShardDocument(int shard) const;   // void when the shard holds no account
    [[nodiscard]] std::set<int> TakeDirtyShards();
    bool LoadShardDocument(int shard, const juce::var& document, juce::String& error);
    [[nodiscard]] bool TakeMetaDirty() noexcept { const bool was = metaDirty_; metaDirty_ = false; return was; }
    // Loading (the server restoring a checkpoint): documents arrive in any order; call FinishLoad() after the last one.
    bool LoadAccountDocument(const std::string& account, const juce::var& document, juce::String& error);
    bool LoadMetaDocument(const juce::var& document, juce::String& error);
    void FinishLoad(); // runs the audit and sets Consistent()
    // A client replica: accounts are set as the server sent them; totals and journal are not replicated.
    bool ApplyAccountDocument(const std::string& account, const juce::var& document, juce::String& error);
    void RemoveAccount(const std::string& account);
    void Clear();

    [[nodiscard]] static bool ValidId(const std::string& id) noexcept;
    [[nodiscard]] static bool ValidTransaction(const std::string& id) noexcept;

private:
    struct Account {
        std::string owner;
        Tokens balance = 0;
        bool frozen = false;
        std::uint64_t revision = 0;
    };
    struct Staged { Account* account; Tokens balance; };

    [[nodiscard]] bool Replayed(const std::string& transaction, Outcome& outcome) const;
    void Remember(const std::string& transaction, std::uint64_t sequence);
    void Record(JournalEntry::Kind kind, const std::string& from, const std::string& to, Tokens amount, const std::string& transaction, const std::string& reason);
    void Touch(const std::string& id, Account& account);
    static bool Add(Tokens a, Tokens b, Tokens& out) noexcept;

    LedgerLimits limits_;
    std::map<std::string, Account> accounts_;
    std::map<std::string, std::set<std::string>> byOwner_;
    Tokens minted_ = 0, burned_ = 0;
    std::uint64_t sequence_ = 0, revisionCounter_ = 0;
    std::deque<JournalEntry> journal_;
    std::deque<std::string> replayOrder_;                // oldest first
    std::map<std::string, std::uint64_t> replayMap_;     // transaction id -> sequence of its last entry
    std::set<std::string> dirty_;
    std::set<int> dirtyShards_;
    std::map<int, std::set<std::string>> shardIndex_;
    bool metaDirty_ = false, consistent_ = true;
};

// ---- Currency translation (specification section 3) ----------------------------------------------------------------
// A currency is a presentation of tokens: named denominations with positive integer token values, optionally a decimal
// unit ("1 credit = 100 tokens", shown as 12.35). It never stores value; it converts exactly in both directions.
struct Denomination { std::string name; Tokens value = 0; };

class Currency {
public:
    // JSON: {"name":"medieval","denominations":[{"name":"copper","value":1},...]} and/or {"unit":"credit","tokensPerUnit":100}.
    // Denomination values must be distinct and positive. Without a denomination worth 1 an amount may not be exactly
    // representable; Break() then refuses rather than lose value.
    static bool Parse(const juce::var& definition, Currency& out, juce::String& error);
    [[nodiscard]] const std::string& Name() const noexcept { return name_; }
    [[nodiscard]] const std::vector<Denomination>& Denominations() const noexcept { return denominations_; } // largest first
    // Greedy largest-first breakdown; false when the amount cannot be shown exactly.
    [[nodiscard]] bool Break(Tokens tokens, std::vector<std::pair<std::string, Tokens>>& out) const;
    // The tokens of a counted breakdown, checked for overflow; false on an unknown denomination or overflow.
    [[nodiscard]] bool Value(const std::vector<std::pair<std::string, Tokens>>& counts, Tokens& out) const;
    // "2 gold, 3 silver, 4 copper", and the reverse ("2 gold 3 silver", commas optional).
    [[nodiscard]] bool Format(Tokens tokens, juce::String& out) const;
    [[nodiscard]] bool ParseText(const juce::String& text, Tokens& out) const;
    // Decimal presentation of a unit currency: 1235 tokens at 100 per unit -> "12.35"; parse is exact (at most
    // log10(tokensPerUnit) decimals, never rounded).
    [[nodiscard]] bool HasUnit() const noexcept { return tokensPerUnit_ > 0; }
    [[nodiscard]] bool FormatDecimal(Tokens tokens, juce::String& out) const;
    [[nodiscard]] bool ParseDecimal(const juce::String& text, Tokens& out) const;

private:
    std::string name_, unit_;
    std::vector<Denomination> denominations_;
    Tokens tokensPerUnit_ = 0;
    int decimals_ = 0;
};

// A game's currencies by name (the Engine ships none; a game or server defines them).
class CurrencyBook {
public:
    bool Define(const juce::var& definition, juce::String& error);
    [[nodiscard]] const Currency* Find(const std::string& name) const;
    [[nodiscard]] std::size_t Size() const noexcept { return currencies_.size(); }
    void Clear() { currencies_.clear(); }
private:
    std::map<std::string, Currency> currencies_;
};
} // namespace ce::economy
