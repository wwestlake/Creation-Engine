# Integer token ledger and currency translation

`Source/Economy/TokenLedger.h` is the Engine's generic, reusable economic foundation (specification:
`D:\0000-VRGame\tech-research\Token-Based-Economy-Specification.md`). The Engine owns exact integer accounting. A game
owns the meaning: which accounts exist, who may mint, what things cost, and which denominations players see. Nothing in
the Engine knows any one game, and it uses the same server world, checkpoint rows and replication path as items
(`ITEMS_AND_INVENTORY.md`), not a parallel system.

## Model

- **Token**: the smallest unit, a signed 64-bit integer. No floating point is used anywhere in storage or arithmetic.
- **Account**: id (letters, digits and `_ - . : { }`, at most 48), optional `owner` (a player id; empty for a system
  account such as a treasury), whole-token `balance` (never negative) and a `frozen` flag (a frozen account can neither
  pay nor be paid).
- **Operations**, each applying completely or not at all:
  `Transfer`, `TransferMany` (an atomic batch of up to 16 legs, each seeing what earlier legs left: a purchase with a tax
  and a seller's share), `Mint` and `Burn`. Authorised creation and removal of value are separate operations with their
  own totals and journal kind, so a transfer can never create or destroy value.
- **Conservation**: the sum of all balances always equals `minted - burned`. `Audit()` checks it. `Minted()` is a
  cumulative audit figure, capped at the 64-bit range for the world's lifetime.
- **Anti-duplication**: a non-empty transaction id (at most 48 characters) makes an operation idempotent. Replaying a
  transaction that already succeeded changes nothing and reports the original outcome (`replayed`). Failed
  transactions are not remembered, so they can be retried. The replay window is the most recent 1024 successful
  transaction ids and **is persisted**, so a retry after a server restart is still caught. A game that needs to
  deduplicate beyond the window must keep its own record.
- **Journal**: the most recent 256 entries (`seq`, kind, accounts, amount, transaction id, reason) are kept and
  persisted, newest last. Older entries are dropped; they never change any balance.
- **Bounded memory**: at most 100000 accounts, 64 per owner, 256 journal entries and 1024 replay ids (all configurable
  through `LedgerLimits`), whatever the activity. The tests run 200000 operations and check the bounds.

## Authority, persistence and replication

The server's `WorldSession` owns the one authoritative `TokenLedger`. Only server code changes it (game plugins through
`engine_ledger_*`); a client request never moves tokens, so a modified client cannot bypass the rules. Game rules (who
may pay whom, prices, taxes, money supply policy) live in the game's server plugin.

- **Persistence**: accounts are stored in a fixed 256 shard rows, `engine.ledger.s.<000-255>` (an account's shard is a
  stable FNV-1a hash of its id), plus one `engine.ledger.meta` row (totals, sequence, replay window, journal tail). The
  store allows only a few thousand keyed rows per world, so one row per account would not scale. Rows are written in
  the checkpoint transaction with the world. The checkpoint always takes every dirty ledger row together and first, so
  a transfer's shards and the meta row can never be split across two checkpoints. A restored ledger runs `Audit()`;
  a failure is logged and `engine_ledger_consistent()` is false (the data is never silently repaired).
- **Replication**: each client is sent, reliably and only on change, the accounts it owns and any opened for it
  (`engine_ledger_access`, at most 32). `GameplayClient::Ledger()` is a read-only replica with the same query API.
  Totals and the journal are server-side only.

## Currencies (specification section 3)

`CurrencyBook` holds a game's named currencies; the Engine ships none. A currency is a presentation only and converts
exactly in both directions:

```json
{"name":"medieval","denominations":[{"name":"copper","value":1},{"name":"silver","value":25},{"name":"gold","value":500},{"name":"platinum","value":10000}]}
{"name":"credits","unit":"credit","tokensPerUnit":100}
```

`Format(tokens)` gives `"1 platinum, 2 gold, 3 silver, 4 copper"`, `ParseText` reads it back; `FormatDecimal(1235)` gives
`"12.35"` and `ParseDecimal("12.35")` gives 1235. An amount that cannot be shown exactly (no denomination of 1 and not
a multiple, or a price finer than one token) is refused, never rounded.

## FRust API (server)

Mutating functions return 0 on success, or a positive result code (`engine_ledger_last_error()` names it: `invalid_id`,
`invalid_amount`, `unknown_account`, `account_exists`, `same_account`, `insufficient`, `overflow`, `frozen`,
`not_empty`, `limit`); -1 when there is no ledger (not a server).

| Function | Purpose |
|---|---|
| `engine_ledger_open(account, owner) -> i64` / `_close(account)` / `_freeze(account, frozen)` | Account lifecycle (close needs an empty balance). |
| `engine_ledger_exists(account) -> bool`, `_balance(account) -> i64` (-1 unknown), `_owner(account)`, `_accounts_of(owner) -> json` | Reads. |
| `engine_ledger_transfer(from, to, amount, txn, reason) -> i64` | One transfer. `txn` "" disables replay protection. |
| `engine_ledger_transfer_json(legs_json, txn, reason) -> i64` | Atomic batch: `[{"from":..,"to":..,"amount":..}]`. |
| `engine_ledger_mint(to, amount, txn, reason)` / `_burn(from, amount, txn, reason)` | Authorised creation and removal. |
| `engine_ledger_replayed() -> bool` | Whether the last operation was a replay of an earlier transaction. |
| `engine_ledger_minted / _burned / _supply() -> i64`, `_audit() -> bool`, `_consistent() -> bool` | Totals and checks. |
| `engine_ledger_journal(count) -> json` | Most recent entries. |
| `engine_ledger_access(player, account, open) -> bool` | Let a player see an account that is not theirs. |
| `engine_currency_define(json) -> bool`, `_format(name, tokens)`, `_format_decimal(name, tokens)`, `_parse(name, text) -> i64`, `_parse_decimal(name, text) -> i64` (-1 refused), `_break(name, tokens) -> json` | Currency translation. |

## Tests

`tests/TokenLedgerSmoke.cpp` (target `CreationEngineTokenLedgerSmoke`): operations and every refusal, atomic batches,
idempotent replay (including across a persisted restart), overflow, frozen accounts, limits and bounded journal/replay
memory after 5000 and 200000 operations, shard persistence of 20000 accounts, tampered-row rejection, replica
application, randomised conservation (sum of balances equals minted minus burned exactly), and currency translation
including the medieval and credit examples and a 1000-purchase no-drift check. The server round trip (restart, replay
window, replication to a client) is exercised by `tests/GameplayIntegration.py` and its fixture.
