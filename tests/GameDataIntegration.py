"""Game-defined data in running Engine processes: an authoritative server whose game script reads an authored catalog and
keeps a runtime inventory in transactions; the inventory must survive graceful restarts and crashes with the world."""

import argparse
import json
from contextlib import ExitStack
from pathlib import Path
import secrets
import tempfile

from DeveloperApiIntegration import result
from GameplayIntegration import Player, poll, server

FIXTURE = Path(__file__).resolve().parent / "GameDataFixture"


def count(active):
    record = result(active.reader, "gamedata.record.get", {"database": "inventory", "collection": "items", "id": "coin"})["record"]
    return None if record is None else record["fields"]["count"]


def player(stack, active, root, passwords, suffix):
    alice = Player(active, root / f"alice-{suffix}", "alice", passwords["alice"])
    stack.callback(alice.stop)
    alice.active()
    return alice


def verify(executable, root):
    root.mkdir()
    passwords = {"alice": secrets.token_hex(24)}
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({"alice": {"secret": passwords["alice"], "move": True, "request": True}}), encoding="utf-8")

    with server(executable, root, "first", "sqlite", accounts, 6, fixture=FIXTURE) as active:
        databases = {item["name"]: item for item in result(active.reader, "gamedata.databases")["databases"]}
        assert databases["catalog"]["scope"] == "authored" and databases["catalog"]["open"], databases
        assert databases["inventory"]["scope"] == "runtime" and databases["inventory"]["open"], databases
        assert count(active) is None
        with ExitStack() as stack:
            alice = player(stack, active, root, passwords, "first")
            alice.commands(request=1, name="push", target="shared")
            poll(lambda: count(active) == 5)
            poll(lambda: (alice.state().get("application") or {}).get("coins") == 5)
            alice.commands(request=2, name="push", target="shared")
            poll(lambda: count(active) == 10)
            # Indexed query over the runtime records through the Developer API.
            found = result(active.reader, "gamedata.query", {"database": "inventory", "collection": "items",
                           "where": {"op": "eq", "field": "owner", "value": "alice"}})
            assert [record["id"] for record in found["records"]] == ["coin"] and found["plan"]["index"] == "by_owner", found
        assert active.stop() == 0

    with server(executable, root, "graceful", "sqlite", accounts, 3600, fixture=FIXTURE) as active:
        assert count(active) == 10, "runtime data recovered after a graceful restart"
        with ExitStack() as stack:
            alice = player(stack, active, root, passwords, "graceful")
            alice.commands(request=1, name="push", target="shared")
            try:
                poll(lambda: count(active) == 15)
            except AssertionError:
                print(alice.state(), count(active), flush=True)
                raise
            
            checkpointed = result(active.reader, "gamedata.databases")["databases"]
        assert active.stop() == 0

    with server(executable, root, "crash", "sqlite", accounts, 6, fixture=FIXTURE) as active:
        assert count(active) == 15
        with ExitStack() as stack:
            alice = player(stack, active, root, passwords, "crash")
            alice.commands(request=1, name="push", target="shared")
            poll(lambda: count(active) == 20)
            # Wait for a checkpoint to cover the write, then lose the process without a clean shutdown.
            revision = active.diagnostics()["revision"]
            poll(lambda: active.diagnostics()["revision"] > revision)
        active.stop(crash=True)

    with server(executable, root, "after-crash", "sqlite", accounts, 6, fixture=FIXTURE) as active:
        assert count(active) == 20, "runtime data recovered from the last checkpoint after a crash"
        assert active.stop() == 0
    print("game data: authored catalog, runtime inventory, transactions, recovery and restart passed", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.work) as work:
        verify(args.server.resolve(), Path(work).resolve() / "data")


if __name__ == "__main__":
    main()
