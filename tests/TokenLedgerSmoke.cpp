// Integer token ledger and currency translation (Source/Economy): exact integer accounting, atomicity, idempotent
// replay, conservation (Audit), overflow refusal, bounded memory, persistence and replica round trips, currencies.
#include "Economy/TokenLedger.h"

#include <iostream>
#include <limits>
#include <random>

using namespace ce::economy;

namespace
{
int passed = 0, failed = 0;
void Require(bool condition, const char* what)
{
    if (condition) { ++passed; return; }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}
constexpr Tokens kMax = std::numeric_limits<Tokens>::max();

// Moves a ledger through its documents the way the server's checkpoint and restore do.
void RoundTrip(const TokenLedger& from, TokenLedger& to, const std::set<std::string>& accounts)
{
    juce::String error;
    to.Clear();
    for (const auto& id : accounts)
        Require(to.LoadAccountDocument(id, juce::JSON::parse(juce::JSON::toString(from.AccountDocument(id))), error), "account document loads");
    Require(to.LoadMetaDocument(juce::JSON::parse(juce::JSON::toString(from.MetaDocument())), error), "meta document loads");
    to.FinishLoad();
}
} // namespace

int main()
{
    // ---- Accounts, mint, burn, transfer ----
    TokenLedger ledger;
    Require(ledger.Open("alice", "p1") == Result::ok && ledger.Open("bob", "p2") == Result::ok && ledger.Open("treasury") == Result::ok, "open accounts");
    Require(ledger.Open("alice") == Result::accountExists, "duplicate account refused");
    Require(ledger.Open("bad id") == Result::invalidId && ledger.Open("") == Result::invalidId, "invalid ids refused");
    Require(ledger.Mint("alice", 1000, "grant1", "starting grant").Ok() && ledger.BalanceOr("alice") == 1000, "mint");
    Require(ledger.Mint("alice", 0).result == Result::invalidAmount && ledger.Mint("alice", -5).result == Result::invalidAmount, "mint of nothing or negative refused");
    Require(ledger.Mint("nobody", 5).result == Result::unknownAccount, "mint to a missing account refused");
    Require(ledger.Transfer("alice", "bob", 300).Ok() && ledger.BalanceOr("alice") == 700 && ledger.BalanceOr("bob") == 300, "transfer");
    Require(ledger.Transfer("alice", "bob", 701).result == Result::insufficient, "overdraft refused");
    Require(ledger.BalanceOr("alice") == 700 && ledger.BalanceOr("bob") == 300, "failed transfer changed nothing");
    Require(ledger.Transfer("alice", "alice", 1).result == Result::sameAccount, "self transfer refused");
    Require(ledger.Transfer("alice", "bob", 0).result == Result::invalidAmount && ledger.Transfer("alice", "bob", -1).result == Result::invalidAmount, "zero and negative transfer refused");
    Require(ledger.Transfer("alice", "ghost", 1).result == Result::unknownAccount, "transfer to a missing account refused");
    Require(ledger.Burn("bob", 100, "fee1", "tax").Ok() && ledger.BalanceOr("bob") == 200 && ledger.Burned() == 100 && ledger.Supply() == 900, "burn");
    Require(ledger.Burn("bob", 201).result == Result::insufficient, "burn beyond balance refused");
    Require(ledger.Audit() && ledger.Minted() == 1000, "audit holds after operations");

    // ---- Atomic batches ----
    Require(ledger.Mint("treasury", 50).Ok(), "fund treasury");
    Require(ledger.TransferMany({{"alice", "bob", 100}, {"bob", "treasury", 250}}, "buy1", "purchase with tax").Ok(), "batch sees earlier legs' result (bob pays 250 after receiving 100)");
    Require(ledger.BalanceOr("alice") == 600 && ledger.BalanceOr("bob") == 50 && ledger.BalanceOr("treasury") == 300, "batch balances");
    const auto before = ledger.BalanceOr("alice");
    Require(ledger.TransferMany({{"alice", "bob", 100}, {"bob", "treasury", 9999}}).result == Result::insufficient, "batch with a failing leg refused");
    Require(ledger.BalanceOr("alice") == before && ledger.BalanceOr("bob") == 50, "failed batch applied no leg");
    Require(ledger.TransferMany({}).result == Result::limit, "empty batch refused");
    std::vector<Leg> many(17, Leg{"alice", "bob", 1});
    Require(ledger.TransferMany(many).result == Result::limit, "over-long batch refused");

    // ---- Idempotency ----
    const auto supplyBefore = ledger.Supply();
    const auto balance = ledger.BalanceOr("alice");
    const auto first = ledger.Transfer("alice", "bob", 10, "txn-a");
    const auto second = ledger.Transfer("alice", "bob", 10, "txn-a");
    Require(first.Ok() && !first.replayed && second.Ok() && second.replayed && second.sequence == first.sequence, "replayed transaction reports the original");
    Require(ledger.BalanceOr("alice") == balance - 10, "replay applied once");
    Require(ledger.Mint("alice", 5, "txn-m").Ok() && ledger.Mint("alice", 5, "txn-m").replayed && ledger.Supply() == supplyBefore + 5, "mint replay applied once");
    Require(ledger.Transfer("alice", "bob", 100000, "txn-fail").result == Result::insufficient, "failed transaction is not remembered");
    Require(ledger.Mint("alice", 100000).Ok() && ledger.Transfer("alice", "bob", 100000, "txn-fail").Ok(), "a failed transaction id may be retried once it can succeed");

    // ---- Overflow, frozen, close ----
    TokenLedger big;
    big.Open("a"); big.Open("b");
    Require(big.Mint("a", kMax).Ok() && big.Mint("a", 1).result == Result::overflow && big.Mint("b", 1).result == Result::overflow, "mint past the 64-bit range refused");
    Require(big.Burn("a", kMax - 5).Ok() && big.Mint("b", 1).result == Result::overflow, "lifetime minted total is capped even after a burn (it is a cumulative audit figure)");
    Require(big.Transfer("a", "b", 5).Ok() && big.Transfer("b", "a", 5).Ok() && big.Audit(), "transfers near the range limit stay exact");
    TokenLedger edge;
    edge.Open("x"); edge.Open("y");
    edge.Mint("x", kMax / 2); edge.Mint("y", kMax / 2);
    Require(edge.Transfer("x", "y", kMax / 2).Ok() && edge.BalanceOr("y") == kMax / 2 * 2 && edge.BalanceOr("x") == 0, "moving a huge balance is exact");
    Require(edge.Audit(), "audit after overflow refusals");
    Require(ledger.SetFrozen("bob", true) == Result::ok && ledger.Transfer("alice", "bob", 1).result == Result::frozen
            && ledger.Transfer("bob", "alice", 1).result == Result::frozen && ledger.Burn("bob", 1).result == Result::frozen, "frozen account cannot pay or be paid");
    ledger.SetFrozen("bob", false);
    Require(ledger.Close("bob") == Result::notEmpty, "cannot close an account holding tokens");
    ledger.Open("empty", "p3");
    Require(ledger.Close("empty") == Result::ok && !ledger.Exists("empty") && ledger.AccountsOf("p3").empty(), "close an empty account");

    // ---- Limits and bounded memory ----
    LedgerLimits tiny;
    tiny.maxAccounts = 5; tiny.maxAccountsPerOwner = 2; tiny.journalEntries = 8; tiny.replayWindow = 4;
    TokenLedger small(tiny);
    Require(small.Open("a", "o") == Result::ok && small.Open("b", "o") == Result::ok && small.Open("c", "o") == Result::limit, "per-owner account limit");
    small.Open("c"); small.Open("d"); small.Open("e");
    Require(small.Open("f") == Result::limit, "account limit");
    small.Mint("a", 1000000);
    for (int i = 0; i < 5000; ++i) small.Transfer(i % 2 ? "a" : "b", i % 2 ? "b" : "a", 1, "t" + std::to_string(i));
    Require(small.JournalSize() <= 8 && small.ReplayWindowSize() <= 4, "journal and replay window stay bounded under heavy activity");
    Require(small.Audit() && small.Supply() == 1000000, "supply conserved after 5000 transfers");
    Require(small.Transfer("a", "b", 1, "t4999").replayed, "newest transaction is still in the window");
    Require(!small.Transfer("a", "b", 1, "t0").replayed, "a transaction older than the window is no longer remembered");
    Require(small.Recent(100).size() == small.JournalSize() && small.Recent(3).size() == 3, "recent journal");

    // ---- Persistence round trip ----
    TokenLedger restored;
    std::set<std::string> ids;
    for (const auto& id : {"alice", "bob", "treasury"}) ids.insert(id);
    RoundTrip(ledger, restored, ids);
    Require(restored.Consistent() && restored.Audit(), "restored ledger is consistent");
    Require(restored.BalanceOr("alice") == ledger.BalanceOr("alice") && restored.BalanceOr("bob") == ledger.BalanceOr("bob")
            && restored.BalanceOr("treasury") == ledger.BalanceOr("treasury"), "balances survive");
    Require(restored.Minted() == ledger.Minted() && restored.Burned() == ledger.Burned() && restored.Sequence() == ledger.Sequence(), "totals survive");
    Require(restored.Transfer("alice", "bob", 10, "txn-a").replayed, "replay window survives a restart (no double spend across restart)");
    Require(restored.Owner("alice") == "p1" && restored.AccountsOf("p1").size() == 1, "owner survives");
    ledger.SetFrozen("treasury", true);
    RoundTrip(ledger, restored, ids);
    Require(restored.Frozen("treasury"), "frozen flag survives");
    ledger.SetFrozen("treasury", false);
    Require(restored.Recent(1).size() == 1 && restored.Recent(1)[0].sequence == ledger.Sequence(), "journal tail survives");

    // Tampered rows are detected, not silently accepted.
    {
        juce::String error;
        TokenLedger bad;
        auto doc = juce::JSON::parse(juce::JSON::toString(ledger.AccountDocument("alice")));
        doc.getDynamicObject()->setProperty("balance", "-5");
        Require(!bad.LoadAccountDocument("alice", doc, error), "negative stored balance refused");
        doc.getDynamicObject()->setProperty("balance", "99999999999999999999");
        Require(!bad.LoadAccountDocument("alice", doc, error), "out-of-range stored balance refused");
        doc.getDynamicObject()->setProperty("balance", "12abc");
        Require(!bad.LoadAccountDocument("alice", doc, error), "non-numeric stored balance refused");
        TokenLedger partial;
        partial.LoadAccountDocument("alice", ledger.AccountDocument("alice"), error);
        partial.LoadMetaDocument(ledger.MetaDocument(), error);
        partial.FinishLoad();
        Require(!partial.Consistent(), "a missing account row makes the audit fail");
    }

    // ---- Replica: dirty tracking and application ----
    TokenLedger server, replica;
    server.Open("p", "owner"); server.Mint("p", 42); server.Open("q", "owner");
    const auto dirty = server.TakeDirty();
    Require(dirty.count("p") && dirty.count("q") && server.TakeDirty().empty(), "dirty accounts reported once");
    juce::String error;
    for (const auto& id : dirty) Require(replica.ApplyAccountDocument(id, server.AccountDocument(id), error), "replica applies");
    Require(replica.BalanceOr("p") == 42 && replica.AccountsOf("owner").size() == 2, "replica follows the server");
    server.Close("q");
    for (const auto& id : server.TakeDirty()) replica.ApplyAccountDocument(id, server.AccountDocument(id), error);
    Require(!replica.Exists("q") && replica.AccountsOf("owner").size() == 1, "replica follows a closed account");
    Require(server.Revision("p") > 0, "revision advances");

    // ---- Randomised conservation and no-drift ----
    {
        TokenLedger fuzz;
        std::mt19937_64 rng(12345);
        for (int i = 0; i < 20; ++i) fuzz.Open("acct" + std::to_string(i), "o" + std::to_string(i % 4));
        Tokens expected = 0;
        for (int i = 0; i < 200000; ++i) {
            const auto a = "acct" + std::to_string(rng() % 20), b = "acct" + std::to_string(rng() % 20);
            const Tokens amount = static_cast<Tokens>(rng() % 5000) - 100;
            switch (rng() % 4) {
            case 0: if (fuzz.Mint(a, amount, "").Ok()) expected += amount; break;
            case 1: if (fuzz.Burn(a, amount, "").Ok()) expected -= amount; break;
            default: fuzz.Transfer(a, b, amount, "x" + std::to_string(rng() % 3000)); break;
            }
        }
        Require(fuzz.Audit() && fuzz.Supply() == expected, "200000 random operations: sum of balances equals minted - burned exactly");
        Require(fuzz.JournalSize() <= fuzz.Limits().journalEntries && fuzz.ReplayWindowSize() <= fuzz.Limits().replayWindow, "randomised run stays bounded");
    }

    // ---- Shard rows: many accounts fit in a fixed number of store rows ----
    {
        TokenLedger world;
        for (int i = 0; i < 20000; ++i) { world.Open("acct" + std::to_string(i), "o" + std::to_string(i % 500)); world.Mint("acct" + std::to_string(i), i + 1); }
        const auto shards = world.TakeDirtyShards();
        Require(shards.size() <= static_cast<std::size_t>(TokenLedger::shardCount), "20000 accounts need at most 256 rows");
        TokenLedger copy;
        juce::String shardError;
        for (const int shard : shards)
            Require(copy.LoadShardDocument(shard, juce::JSON::parse(juce::JSON::toString(world.ShardDocument(shard))), shardError), "shard document loads");
        Require(copy.LoadMetaDocument(juce::JSON::parse(juce::JSON::toString(world.MetaDocument())), shardError), "meta loads");
        copy.FinishLoad();
        Require(copy.AccountCount() == 20000 && copy.Consistent() && copy.BalanceOr("acct19999") == 20000, "20000 accounts restore from shard rows and audit clean");
        world.Transfer("acct1", "acct2", 1);
        Require(world.TakeDirtyShards().size() <= 2, "a transfer dirties at most two shard rows");
        auto bad = juce::JSON::parse(juce::JSON::toString(world.ShardDocument(TokenLedger::ShardOf("acct1"))));
        TokenLedger wrong;
        Require(!wrong.LoadShardDocument((TokenLedger::ShardOf("acct1") + 1) % TokenLedger::shardCount, bad, shardError), "an account in the wrong shard is refused");
        for (int i = 0; i < 20000; ++i) world.Burn("acct" + std::to_string(i), 1 + (i % 2 ? 0 : 0));
        Require(world.Audit(), "audit after burning from every account");
    }

    // ---- Currencies ----
    CurrencyBook book;
    Require(book.Define(juce::JSON::parse(R"({"name":"medieval","denominations":[{"name":"copper","value":1},{"name":"silver","value":25},{"name":"gold","value":500},{"name":"platinum","value":10000}]})"), error), "define medieval currency");
    Require(book.Define(juce::JSON::parse(R"({"name":"credits","unit":"credit","tokensPerUnit":100})"), error), "define futuristic currency");
    const auto* medieval = book.Find("medieval");
    const auto* credits = book.Find("credits");
    Require(medieval && credits, "currencies found");
    juce::String text;
    Tokens value = 0;
    Require(medieval->Format(10000 + 2 * 500 + 3 * 25 + 4, text) && text == "1 platinum, 2 gold, 3 silver, 4 copper", "mixed denomination format");
    Require(medieval->ParseText(text, value) && value == 11079, "mixed denomination parse is exact");
    Require(medieval->ParseText("4 COPPER 3 Silver", value) && value == 79, "parse ignores case and commas");
    Require(!medieval->ParseText("3 dragons", value) && !medieval->ParseText("3", value) && !medieval->ParseText("", value), "unknown or malformed text refused");
    Require(medieval->Format(0, text) && text == "0 copper", "zero shows in the smallest denomination");
    Require(!medieval->Format(-1, text), "negative amount has no presentation");
    Require(!medieval->ParseText("99999999999999999 platinum", value), "overflowing amount refused");
    Require(credits->FormatDecimal(1235, text) && text == "12.35", "decimal credits: 1235 tokens is 12.35");
    Require(credits->ParseDecimal("12.35", value) && value == 1235 && credits->ParseDecimal("12.3", value) && value == 1230 && credits->ParseDecimal("7", value) && value == 700, "decimal parse");
    Require(!credits->ParseDecimal("12.345", value), "a price finer than one token is refused, never rounded");
    Require(credits->FormatDecimal(5, text) && text == "0.05", "sub-unit amounts keep their leading zero");
    Require(!book.Define(juce::JSON::parse(R"({"name":"x","denominations":[{"name":"a","value":0}]})"), error), "zero-value denomination refused");
    Require(!book.Define(juce::JSON::parse(R"({"name":"x","denominations":[{"name":"a","value":2},{"name":"b","value":2}]})"), error), "duplicate value refused");
    Require(!book.Define(juce::JSON::parse(R"({"name":"x","tokensPerUnit":50})"), error), "non power of ten unit refused");
    Require(book.Define(juce::JSON::parse(R"({"name":"coarse","denominations":[{"name":"five","value":5}]})"), error), "currency without a 1-token denomination");
    Require(!book.Find("coarse")->Format(7, text) && book.Find("coarse")->Format(10, text) && text == "2 five", "unrepresentable amount is refused, not rounded");
    // Repeated transactions in a currency introduce no drift: pay 12.35 credits 1000 times.
    {
        TokenLedger shop;
        shop.Open("buyer"); shop.Open("seller");
        shop.Mint("buyer", 1235 * 1000);
        Tokens price = 0;
        (void)credits->ParseDecimal("12.35", price);
        for (int i = 0; i < 1000; ++i) shop.Transfer("buyer", "seller", price);
        Require(shop.BalanceOr("buyer") == 0 && shop.BalanceOr("seller") == 1235000 && shop.Audit(), "1000 purchases of 12.35 credits leave no drift");
    }

    std::cout << "TokenLedgerSmoke " << passed << "/" << (passed + failed) << "\n";
    return failed == 0 ? 0 : 1;
}
