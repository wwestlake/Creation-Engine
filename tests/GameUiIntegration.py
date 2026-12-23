"""Exercise the native gameplay UI and read/control authority across real desktop clients."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import secrets
import subprocess
import tempfile
import time

from DeveloperApiIntegration import Client, host, raw, result, unused_port
from GameplayIntegration import client_args, load, poll, server


def ui(control):
    return result(control, "ui.inspect", {"detail": "full"})


def instance(report, name):
    return next((entry for entry in report["instances"] if entry["id"] == name), None)


def value(report, name, component, prop):
    selected = instance(report, name)
    if not selected:
        return None
    node = next((node for node in selected["components"] if node["id"] == component), None)
    return (node or {}).get("properties", {}).get(prop)


def click(control, x, y):
    report = ui(control)
    width, height = report["viewportWidth"], report["viewportHeight"]
    scale = min(width / 800, height / 450)
    command = {"action": "click", "x": (width - scale * 800) / 2 + x * scale,
               "y": (height - scale * 450) / 2 + y * scale}
    assert result(control, "ui.input", command)["handled"], (command, report)


def local(executable, root):
    client_port = unused_port()
    with host(executable, root, "editor", env_overrides={
        "DJEHUTI_DEV_RUNTIME_CLIENT_PORT": str(client_port), "DJEHUTI_DEV_GAME_UI_FIXTURE": "1",
        "DJEHUTI_DEV_UI_ANCHOR_FIXTURE": "1",
        "DJEHUTI_DEV_RUNTIME_FIXTURE": str(Path(__file__).resolve().parent / "GameUiFixture"),
    }) as (_, _, env, _):
        control = Client(f"http://127.0.0.1:{client_port}", env["DJEHUTI_DEV_CONTROL_TOKEN"])
        denied, _ = raw(client_port, "POST", "/v1/commands/ui.input", env["DJEHUTI_DEV_READ_TOKEN"], "{}")
        assert denied == 403
        result(control, "runtime.start", {"source": "fixture"})
        result(control, "runtime.pause")
        ready = ui(control)
        assert not ready["scriptError"] and ready["callbacks"] >= 1, ready
        assert instance(ready, "world")["anchor"] == "ui-anchor", ready
        assert value(ready, "hud", "signal.value", "text") == "Live session", ready
        click(control, 151, 163)
        preview = ui(control)
        assert value(preview, "settings", "name", "text") == "Player", preview
        assert len(value(preview, "settings", "rows", "items")) == 6, preview
        click(control, 323, 149)
        assert instance(ui(control), "settings")["focus"] == "name"
        assert result(control, "ui.input", {"action": "key", "key": "X"})["handled"]
        value_after = value(ui(control), "settings", "name", "text")
        assert value_after.lower() == "playerx", value_after
        click(control, 314, 346)
        assert not instance(ui(control), "settings")["visible"]
        ray = {"action": "ray", "ox": 0, "oy": 1.64, "oz": 1, "dx": 0, "dy": 0, "dz": -1}
        assert result(control, "ui.input", ray)["handled"]
        report = poll(lambda: (current if value(current := ui(control), "world", "signal", "text") == "Input received" else None))
        assert report["resources"]["worldSurfaces"] == 1, report
        poll(lambda: ui(control)["worldTextures"] == 1)
        assert all(report[field] >= 0 for field in ["instantiateUs", "bindingUs", "inputUs", "renderUs"]), report
        measurements = {field: report[field]
                        for field in ["instantiateUs", "bindingUs", "inputUs", "renderUs", "resources"]}
        measurements["layoutUs"] = {entry["id"]: entry["layoutUs"] for entry in report["instances"]}
        print("Local UI measurements", json.dumps(measurements), flush=True)
        result(control, "runtime.step", {"ticks": 100})
        poll(lambda: (snapshot if (snapshot := ui(control))["worldTextures"] == 0
                      and snapshot["resources"]["worldBytes"] == 0 else None))
        result(control, "runtime.stop")
        clean = ui(control)
        assert not clean["instances"] and clean["resources"]["worldBytes"] == 0, clean


class Desktop:
    def __init__(self, editor, running, root, name, secret):
        self.output = root / f"{name}.json"
        port = unused_port()
        read, control = secrets.token_hex(32), secrets.token_hex(32)
        self.controller = Client(f"http://127.0.0.1:{port}", control)
        self.reader = Client(f"http://127.0.0.1:{port}", read)
        env = dict(os.environ, DJEHUTI_GAMEPLAY_SECRET=secret, DJEHUTI_DEV_ENABLE="1", DJEHUTI_DEV_PORT=str(port),
                   DJEHUTI_DEV_READ_TOKEN=read, DJEHUTI_DEV_CONTROL_TOKEN=control, DJEHUTI_DEV_GAME_UI_FIXTURE="1")
        args = [*client_args(running, name), "--ui-fixture", "--client-output", self.output]
        self.process = subprocess.Popen([str(editor), *map(str, args)], cwd=editor.parent, env=env,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ready(self):
        def active():
            data = load(self.output)
            report = data.get("gameUi", {})
            return data if data.get("state") == "active" and report.get("callbacks", 0) else None
        return poll(active, duration=40, process=self.process)

    def stop(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=15)


def remote(server_exe, editor, root):
    root.mkdir()
    secrets_by_player = {name: secrets.token_hex(24) for name in ("alice", "bob")}
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({name: {"secret": token, "move": True, "request": name == "alice"}
                                    for name, token in secrets_by_player.items()}), encoding="utf-8")
    with server(server_exe, root, "server", "memory", accounts, 30) as running, ExitStack() as stack:
        assert all(not command["available"] for command in running.reader.discovery()["commands"]
                   if command["id"].startswith("ui."))
        def launch(name):
            client = Desktop(editor, running, root, name, secrets_by_player[name])
            stack.callback(client.stop)
            return client

        alice, bob = launch("alice"), launch("bob")
        identity = alice.ready()["entity"]
        bob.ready()
        click(alice.controller, 150, 165)
        assert instance(ui(alice.controller), "settings")
        assert not instance(ui(bob.reader), "settings")
        click(alice.controller, 315, 344)
        began = time.monotonic()
        click(alice.controller, 149, 219)
        poll(lambda: load(alice.output).get("resultOk"))
        def score(client):
            return value(ui(client.reader), "hud", "score", "text") == "1"
        poll(lambda: score(alice) and score(bob))
        print(f"Two clients observed the HUD update in {(time.monotonic() - began)*1000:.0f} ms.", flush=True)
        click(bob.controller, 150, 219)
        denied = poll(lambda: (state if (state := load(bob.output)).get("resultSeq", 0) > 0 else None))
        assert not denied["resultOk"] and score(alice) and score(bob), denied
        time.sleep(6)   # let the load allowance after the join end; a client dropped inside it lingers for 90 s
        before = load(bob.output)["tick"]
        alice.stop()
        poll(lambda: not any(player.get("player") == "alice" for player in running.diagnostics()["clients"]), duration=20)
        # Use a separate diagnostics file for the replacement process.
        alice.output.unlink()
        again = launch("alice")
        assert again.ready()["entity"] == identity and score(again)
        witness = load(bob.output)
        assert witness["state"] == "active" and witness["tick"] > before
        assert not instance(ui(again.reader), "settings")
        assert running.stop() == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--case", choices=("local", "remote"), action="append")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.work) as scratch:
        root = Path(scratch).resolve()
        cases = args.case or ("local", "remote")
        if "local" in cases:
            local(args.editor.resolve(), root / "local")
        if "remote" in cases:
            remote(args.server.resolve(), args.editor.resolve(), root / "remote")


if __name__ == "__main__":
    main()
