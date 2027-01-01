"""Exercise streamed authority, generated Jolt and renderer descriptors, and region recovery."""

import argparse
from contextlib import ExitStack
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import secrets
import statistics
import subprocess
import tempfile
import time

from GameplayIntegration import Player, base_args, client_args, load, poll, pose, run, server, set_commands

FIXTURE = Path(__file__).resolve().parent / "SpatialFixture"
OPTIONS = ["--region-size", "4", "--stream-radius", "0"]


def memory_of(process):
    if os.name != "nt":
        return int(Path(f"/proc/{process.pid}/statm").read_text().split()[1]) * os.sysconf("SC_PAGE_SIZE")

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (name, ctypes.c_size_t) for name in ("peak", "working", "peak_paged", "paged",
                                                "peak_nonpaged", "nonpaged", "pagefile", "peak_pagefile")
        ]

    kernel = ctypes.WinDLL("kernel32")
    psapi = ctypes.WinDLL("psapi")
    kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
    handle = kernel.OpenProcess(0x0410, False, process.pid)
    if not handle:
        return 0
    try:
        counters = Counters()
        counters.cb = ctypes.sizeof(counters)
        return counters.working if psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb) else 0
    finally:
        kernel.CloseHandle(handle)


def current(player, predicate):
    def sample():
        state = player.state()
        return state if state and predicate(state) else None
    try:
        return poll(sample, duration=22, process=player.process)
    except AssertionError as error:
        raise AssertionError(f"{player.name}: {error}. Last client state: {player.state()}") from error


def visible(player, entity):
    return current(player, lambda state: bool(pose(state, entity)))


def surface(player, entity=None):
    def find(state):
        return next((entry for entry in state.get("surfaces", [])
                     if entry["name"] == "generated-platform" and (entity is None or entry["entity"] == entity)), None)
    state = current(player, find)
    return state, find(state)


def launch(stack, running, root, passwords, name, stage):
    player = Player(running, root / f"{name}-{stage}", name, passwords[name])
    stack.callback(player.stop)
    try:
        player.active()
    except AssertionError as error:
        raise AssertionError(f"{name} could not enter {stage}. Last client state: {player.state()}") from error
    return player


class Controlled:
    def __init__(self, player):
        self.player = player
        self.seq = 0
        self.identity = player.active()["entity"]

    def request(self, target, allowed=True, args=None, unchecked=False):
        self.seq += 1
        extra = {} if args is None else {"args": args, "unchecked": unchecked}
        self.player.commands(request=self.seq, target=target, name="fixture-operation", **extra)
        response = current(self.player, lambda state: state.get("resultSeq") == self.seq)
        assert response["resultOk"] == allowed, response

    def walk(self, direction, arrival):
        center = {"left-marker": -6.0, "middle-marker": -2.0, "right-marker": 6.0}[arrival]
        began = time.monotonic()
        movement = direction * 1000
        stopped_at = 0
        first_sync = None
        self.player.commands(x=movement)

        def reached(state):
            nonlocal movement, stopped_at, first_sync
            own = pose(state, self.identity)
            if not own:
                return False
            distance = center - own[0]
            visible = abs(distance) < 2.0 and pose(state, arrival)
            if visible and first_sync is None:
                first_sync = (time.monotonic() - began) * 1000.0

            # Settle in the interior. A received baseline can describe an earlier tick.
            command = 0
            if abs(distance) >= 0.75:
                speed = 1000 if abs(distance) > 4.5 else 350
                command = speed if distance > 0 else -speed
            if command != movement:
                self.player.commands(x=command)
                movement = command
                stopped_at = state["tick"]
            return visible and movement == 0 and state["tick"] >= stopped_at + 12

        try:
            state = current(self.player, reached)
        finally:
            self.player.commands(x=0)
        return first_sync, state


def spatial(running):
    read = running.diagnostics()
    value = read["spatial"]
    assert not value["error"], value
    return value


def wait_count(running, key, count):
    return poll(lambda: (value if (value := spatial(running))[key] == count else None), duration=20)


def verify_local(executable, root, provider):
    root.mkdir()
    commands, report = root / "commands.json", root / "local.json"
    set_commands(commands, name="fixture-operation", target="left-marker")
    args = [*base_args(root, provider, FIXTURE), *OPTIONS, "--stream-shape", "face-distance", "--local", "--ticks", "16",
            "--commands", commands, "--client-output", report]
    run(executable, args, dict(os.environ, DJEHUTI_DEV_ENABLE="0"))
    state = json.loads(report.read_text(encoding="utf-8"))
    assert state["spatial"]["shape"] == "face-distance", state
    assert state["spatial"]["surfaces"] == 1 and state["spatial"]["colliders"] == 1, state
    runtime = next(entry for entry in state["spatial"]["membership"] if entry["entity"] not in {
        "driver-a", "driver-b", "left-marker", "replace-marker", "move-marker", "erase-marker", "terrain-marker", "physics-probe", "ground"})
    assert runtime["region"] == "-2,0,0", runtime
    set_commands(commands)
    run(executable, args, dict(os.environ, DJEHUTI_DEV_ENABLE="0"))
    restored = json.loads(report.read_text(encoding="utf-8"))
    if provider != "memory":
        assert restored["spatial"]["surfaces"] == 1 and restored["spatial"]["colliders"] == 1, restored
        assert any(row["entity"] == runtime["entity"] for row in restored["spatial"]["membership"]), restored


def verify_remote(executable, root, provider):
    root.mkdir()
    passwords = {name: secrets.token_hex(24) for name in ("alice", "bob")}
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({name: {"secret": secret, "move": True, "request": name == "alice"}
                                    for name, secret in passwords.items()}), encoding="utf-8")
    latencies = []
    with server(executable, root, "first", provider, accounts, 9, options=OPTIONS, fixture=FIXTURE) as running:
        with ExitStack() as stack:
            alice = Controlled(launch(stack, running, root, passwords, "alice", "first"))
            bob = Controlled(launch(stack, running, root, passwords, "bob", "first"))
            left = visible(alice.player, "left-marker")
            right = visible(bob.player, "right-marker")
            assert not pose(left, "right-marker") and not pose(right, "left-marker")
            ownership = spatial(running)
            assert "-2,0,0" in ownership["resident"] and "1,0,0" in ownership["resident"]
            assert ownership["directoryCount"] >= 52 and len(ownership["resident"]) == 2, ownership
            bob.request("left-marker", allowed=False)
            bob.request("erase-marker", allowed=False)
            before = memory_of(running.process)

            alice.request("left-marker")
            # The surface entry appears with its first part; wait until the whole generated mesh has arrived.
            current(alice.player, lambda state: any(item["name"] == "generated-platform" and item["bytes"] > 65536
                                                    for item in state.get("surfaces", [])))
            transferred, generated = surface(alice.player)
            identity = generated["entity"]
            assert generated["bytes"] > 65536 and transferred["spatialParts"] > 4, transferred
            assert not any(item["entity"] == identity for item in bob.player.state().get("surfaces", []))
            wait_count(running, "colliders", 1)
            def supported(state):
                body = pose(state, "physics-probe")
                return (state["tick"] >= transferred["tick"] + 54 and body
                        and 1.28 < body[1] < 1.5 and abs(body[7]) < 0.2)
            current(alice.player, supported)
            alice.request("replace-marker")
            current(alice.player, lambda state: any(item["entity"] == identity and item["bytes"] < 4096 for item in state["surfaces"]))
            alice.request("erase-marker")
            wait_count(running, "surfaces", 0)
            wait_count(running, "colliders", 0)
            current(alice.player, lambda state: not state["surfaces"])
            # A volumetric chunk: FRust hands a Vector<f32> field to the engine, a worker meshes it and cooks its collision, and the
            # result installs on the simulation thread. The client receives the surface; the server keeps the collision.
            alice.request("terrain-marker")
            wait_count(running, "surfaces", 1)
            wait_count(running, "colliders", 1)
            current(alice.player, lambda state: any(item["name"] == "terrain-chunk" and item["bytes"] > 2048 for item in state["surfaces"]))
            jobs = running.diagnostics()["jobs"]
            assert int(jobs["delivered"]) >= 1 and int(jobs["failed"]) == 0 and not jobs["fieldError"], jobs
            alice.request("erase-marker")
            wait_count(running, "surfaces", 0)
            wait_count(running, "colliders", 0)
            for _ in range(3):
                alice.request("left-marker")
                surface(alice.player)
                alice.request("erase-marker")
                wait_count(running, "runtimeEntities", 0)
                current(alice.player, lambda state: not state["surfaces"])
                latencies.append(alice.walk(1, "middle-marker")[0])
                assert not pose(alice.player.state(), "left-marker")
                latencies.append(alice.walk(-1, "left-marker")[0])
                assert sum(record[0] == "left-marker" for record in alice.player.state()["poses"]) == 1
            counts = spatial(running)
            assert counts["surfaces"] == counts["colliders"] == 0 and int(counts["unloads"]) >= 6, counts
            after = memory_of(running.process)

            alice.request("left-marker")
            _, generated = surface(alice.player)
            identity = generated["entity"]
            alice.request("move-marker")
            current(alice.player, lambda state: not any(item["entity"] == identity for item in state["surfaces"]))
            latencies.append(alice.walk(1, "middle-marker")[0])
            _, moved = surface(alice.player, identity)
            assert moved["entity"] == identity
            at = spatial(running)
            assert any(row["entity"] == identity and row["region"] == "-1,0,0" for row in at["membership"])
            latencies.append(bob.walk(-1, "middle-marker")[0])
            surface(bob.player, identity)
            latencies.append(bob.walk(1, "right-marker")[0])
            bob_before = bob.player.state()["tick"]
            time.sleep(6)   # a client killed during its 4 s load allowance is only dropped after the 90 s load silence limit
            returning = alice.player
            returning.stop(hard=True)
            poll(lambda: bob.player.state()["tick"] > bob_before + 2)
            poll(lambda: not any(player["player"] == "alice" for player in running.diagnostics()["clients"]), duration=20)
            rejoined = launch(stack, running, root, passwords, "alice", "rejoin")
            assert rejoined.active()["entity"] == alice.identity
            surface(rejoined, identity)
            current(bob.player, lambda state: state["state"] == "active" and state["tick"] > bob_before + 6)
            metrics = running.diagnostics()
            measured = metrics["spatial"]
            assert int(metrics["syncFailures"]) == 0, metrics
        assert running.stop() == 0

    if provider != "memory":
        with server(executable, root, "graceful", provider, accounts, 3600, options=OPTIONS, fixture=FIXTURE) as running:
            with ExitStack() as stack:
                alice = Controlled(launch(stack, running, root, passwords, "alice", "graceful"))
                bob = launch(stack, running, root, passwords, "bob", "graceful")
                visible(bob, "right-marker")
                surface(alice.player, identity)
                wait_count(running, "colliders", 1)
                committed = running.diagnostics()["revision"]
                alice.walk(-1, "left-marker")
                alice.request("left-marker")
                _, pending = surface(alice.player)
                assert pending["entity"] != identity and running.diagnostics()["revision"] == committed
                running.stop(crash=True)
        with server(executable, root, "forced", provider, accounts, 9, options=OPTIONS, fixture=FIXTURE) as running:
            with ExitStack() as stack:
                alice = Controlled(launch(stack, running, root, passwords, "alice", "forced"))
                visible(launch(stack, running, root, passwords, "bob", "forced"), "right-marker")
                surface(alice.player, identity)
                wait_count(running, "colliders", 1)
                alice.walk(-1, "left-marker")
                assert not any(item["entity"] == pending["entity"] for item in alice.player.state().get("surfaces", []))
            assert running.stop() == 0

    megabyte = 1024 * 1024
    print(f"{provider}: 2 clients, 59 authored objects, 4 m regions. "
          f"Loads {measured['loads']}, unloads {measured['unloads']}. Mean load {measured['meanLoadMicros']} us, "
          f"unload {measured['meanUnloadMicros']} us, create {measured['meanCreateMicros']} us, "
          f"geometry {measured['meanGeometryMicros']} us, server tick {metrics['meanTickMicros']} us. "
          f"Traverse-and-sync median {statistics.median(latencies):.0f} ms. "
          f"Server working set {before / megabyte:.1f} MiB before and {after / megabyte:.1f} MiB after 3 cycles.",
          flush=True)


BRUSH = [6.0, 6.0, 8.0, 3.0, 1, "carve", [1.0, 0.5, 0.25], True]


def triangles(running):
    value = spatial(running)
    return int(value["surfaceTriangles"]), int(value["colliderTriangles"])


def terrain_state(player):
    return next(item for item in player.state()["surfaces"] if item["name"] == "terrain-chunk")


def settle(running, wanted_delivered):
    """Waits for the worker's result to install: the delivered count reaches the wanted value and nothing is queued."""
    def done():
        jobs = running.diagnostics()["jobs"]
        assert int(jobs["failed"]) == 0 and not jobs["fieldError"], jobs
        return jobs if int(jobs["delivered"]) >= wanted_delivered and not int(jobs["queued"]) and not int(jobs["running"]) else None
    return poll(done, duration=30)


def verify_terrain_edit(executable, root, provider):
    """Client request with typed arguments -> server validation -> FRust field edit -> worker remesh -> collision
    reconstruction -> replication -> persistence."""
    root.mkdir()
    password = secrets.token_hex(24)
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({"alice": {"secret": password, "move": True, "request": True}}), encoding="utf-8")
    passwords = {"alice": password}

    with server(executable, root, "edit", provider, accounts, 3600, options=OPTIONS, fixture=FIXTURE) as running:
        with ExitStack() as stack:
            alice = Controlled(launch(stack, running, root, passwords, "alice", "edit"))
            alice.request("terrain-marker")
            wait_count(running, "surfaces", 1)
            wait_count(running, "colliders", 1)
            first = settle(running, 1)
            current(alice.player, lambda state: any(item["name"] == "terrain-chunk" and item["bytes"] > 2048 for item in state["surfaces"]))
            before_bytes = terrain_state(alice.player)["bytes"]
            before_surface, before_collider = triangles(running)
            assert before_surface == before_collider > 0, (before_surface, before_collider)
            rejected_before = int(running.diagnostics()["rejected"])

            # Eight typed arguments: more than four, covering number, integer, text, an f32 array and a boolean.
            alice.request("terrain-marker", args=BRUSH)
            applied = current(alice.player, lambda state: state.get("application", {}).get("edits") == 1)
            assert applied["application"]["solid_after"] < applied["application"]["solid_before"], applied["application"]
            settle(running, int(first["delivered"]) + 1)
            current(alice.player, lambda state: terrain_state(alice.player)["bytes"] != before_bytes)
            edited_surface, edited_collider = triangles(running)
            assert edited_surface == edited_collider and edited_surface != before_surface, (before_surface, edited_surface, edited_collider)
            assert int(running.diagnostics()["rejected"]) == rejected_before

            # A validate-only request (the boolean is false): handled, nothing changes.
            alice.request("terrain-marker", args=[*BRUSH[:7], False])
            time.sleep(1.5)
            assert triangles(running) == (edited_surface, edited_collider)
            assert alice.player.state()["application"]["edits"] == 1

            # The engine accepts any well-formed list; the handler owns the meaning and refuses these.
            refusals = [
                [6.0, 6.0, 8.0, 9.0, 1, "too-large", [1.0, 0.5, 0.25], True],   # radius out of range
                [6, 6.0, 8.0, 3.0, 1, "wrong-kind", [1.0, 0.5, 0.25], True],    # an integer where a number is expected
                [6.0, 6.0, 8.0, 3.0, 1, "", [1.0, 0.5, 0.25], True],            # empty label
                [6.0, 6.0, 8.0, 3.0, 1, "short", [1.0, 0.5], True],             # brush weights of the wrong length
                list(range(32)),                                                  # the count limit itself
            ]
            for index, args in enumerate(refusals, start=1):
                alice.request("terrain-marker", args=args)
                current(alice.player, lambda state, wanted=index: state.get("application", {}).get("refused") == wanted)
            assert triangles(running) == (edited_surface, edited_collider)
            assert alice.player.state()["application"]["edits"] == 1
            assert int(running.diagnostics()["rejected"]) == rejected_before

            # The engine itself refuses malformed or oversized lists: the result carries ok = false and no handler runs.
            malformed = [
                {"not": "a list"},
                [{"nested": 1}],
                [[1, "x"]],
                [[]],
                [[[1]]],
                [None],
                list(range(33)),                                    # one past the argument-count limit
                ["x" * 1025],                                       # one past the text limit
                [list(range(4097))],                                # one past the element limit
                [list(range(4096)), "x"],                           # inside the element limit, one byte past the byte limit
            ]
            for args in malformed:
                alice.request("terrain-marker", allowed=False, args=args, unchecked=True)
            assert int(running.diagnostics()["rejected"]) == rejected_before + len(malformed)
            assert triangles(running) == (edited_surface, edited_collider)
            assert alice.player.state()["application"]["refused"] == len(refusals)

            # Fill part of it back in.
            alice.request("terrain-marker", args=[6.0, 6.0, 8.5, 2.0, 2, "fill", [1.0, 0.0, 0.0], True])
            current(alice.player, lambda state: state.get("application", {}).get("edits") == 2)
            settle(running, int(first["delivered"]) + 2)
            final_surface, final_collider = triangles(running)
            assert final_surface == final_collider and final_surface != edited_surface, (edited_surface, final_surface, final_collider)
            solid_after = alice.player.state()["application"]["solid_after"]
            jobs = running.diagnostics()["jobs"]
            assert int(jobs["failed"]) == 0 and not jobs["fieldError"], jobs
        assert running.stop() == 0

    persisted = "persistence checked on the disk providers"
    if provider != "memory":
        with server(executable, root, "edit-restart", provider, accounts, 3600, options=OPTIONS, fixture=FIXTURE) as running:
            with ExitStack() as stack:
                alice = Controlled(launch(stack, running, root, passwords, "alice", "edit-restart"))
                wait_count(running, "surfaces", 1)
                wait_count(running, "colliders", 1)
                # The edited surface and its rebuilt collision came back from the checkpoint.
                assert triangles(running) == (final_surface, final_collider)
                current(alice.player, lambda state: any(item["name"] == "terrain-chunk" for item in state["surfaces"]))
                before_bytes = terrain_state(alice.player)["bytes"]
                delivered = int(running.diagnostics()["jobs"]["delivered"])
                alice.request("terrain-marker", args=[5.0, 6.0, 4.0, 2.0, 1, "after-restart", [1.0, 1.0, 1.0], True])
                after = current(alice.player, lambda state: state.get("application", {}).get("edits") == 3)
                # The stored field survived: the edit began from the field the last session ended with.
                assert after["application"]["solid_before"] == solid_after, (after["application"], solid_after)
                settle(running, delivered + 1)
                current(alice.player, lambda state: terrain_state(alice.player)["bytes"] != before_bytes)
                changed_surface, changed_collider = triangles(running)
                assert changed_surface == changed_collider and changed_surface != final_surface
            assert running.stop() == 0
        persisted = "persisted across a restart"
    print(f"{provider}: terrain edit with 8 typed arguments, {len(malformed)} malformed lists refused, "
          f"{before_surface} -> {edited_surface} -> {final_surface} triangles, collision rebuilt, {persisted}.", flush=True)


def verify_hitch(executable, root):
    """A joined client that stops servicing its connection for a few seconds, as one does while loading, is kept."""
    if os.name != "nt":
        return
    root.mkdir()
    password = secrets.token_hex(24)
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({"alice": {"secret": password, "move": True, "request": True}}), encoding="utf-8")
    ntdll, kernel = ctypes.WinDLL("ntdll"), ctypes.WinDLL("kernel32")
    kernel.OpenProcess.restype = wintypes.HANDLE
    ntdll.NtSuspendProcess.argtypes = ntdll.NtResumeProcess.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    with server(executable, root, "hitch", "memory", accounts, 30, options=OPTIONS, fixture=FIXTURE) as running, ExitStack() as stack:
        alice = Controlled(launch(stack, running, root, {"alice": password}, "alice", "hitch"))
        alice.player.commands(x=300)
        time.sleep(1.0)
        alice.player.commands(x=0)
        time.sleep(3.0)   # the long allowance made for loading has been withdrawn by now
        handle = kernel.OpenProcess(0x0800, False, alice.player.process.pid)
        assert handle
        try:
            assert ntdll.NtSuspendProcess(handle) == 0
            time.sleep(4.0)
        finally:
            ntdll.NtResumeProcess(handle)
            kernel.CloseHandle(handle)
        time.sleep(2.0)
        state = current(alice.player, lambda state: state.get("state") in ("active", "disconnected"))
        assert state["state"] == "active", state["reason"]
        # Moving afterwards proves the server still holds this connection, not only that the client has not yet noticed.
        alice.walk(1, "middle-marker")
        assert running.stop() == 0
    print("A client silent for 4 s kept its connection.", flush=True)


def verify_gpu(executable, editor, root):
    root.mkdir()
    passwords = {name: secrets.token_hex(24) for name in ("alice", "bob")}
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({name: {"secret": secret, "move": True, "request": True}
                                    for name, secret in passwords.items()}), encoding="utf-8")
    output = root / "viewport.json"
    with server(executable, root, "desktop", "memory", accounts, 30,
                options=["--region-size", "4", "--stream-radius", "3"], fixture=FIXTURE) as running, ExitStack() as stack:
        alice = Controlled(launch(stack, running, root, passwords, "alice", "gui-sender"))
        args = [*client_args(running, "bob"), "--client-output", output]
        process = subprocess.Popen([str(editor), *map(str, args)], cwd=editor.parent,
                                   env=dict(os.environ, DJEHUTI_GAMEPLAY_SECRET=passwords["bob"]),
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def stop():
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)

        stack.callback(stop)
        poll(lambda: load(output).get("state") == "active", duration=40, process=process)
        visible(alice.player, "left-marker")
        alice.request("left-marker")
        poll(lambda: load(output).get("generatedMeshes") == 1, duration=25, process=process)
        alice.request("erase-marker")
        poll(lambda: load(output).get("generatedMeshes") == 0, duration=25, process=process)
        assert running.stop() == 0
    print("The desktop viewport uploaded and released a streamed generated mesh in its live OpenGL context.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--editor", type=Path)
    parser.add_argument("--provider", choices=("memory", "sqlite", "rocksdb"), action="append")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.work) as directory:
        root = Path(directory).resolve()
        if args.editor:
            verify_gpu(args.server.resolve(), args.editor.resolve(), root / "viewport")
            return
        try:
            verify_hitch(args.server.resolve(), root / "hitch")
            for provider in args.provider or ("memory", "sqlite", "rocksdb"):
                verify_local(args.server.resolve(), root / f"{provider}-local", provider)
                verify_remote(args.server.resolve(), root / provider, provider)
        except BaseException:
            # The directory is removed on the way out, so each client's side of a failure is printed now.
            for log in sorted(root.rglob("client.log")):
                lines = [line for line in log.read_text(errors="replace").splitlines() if "[net]" in line]
                print(f"--- {log.parent.relative_to(root)}", *lines[-20:], sep="\n", flush=True)
            raise
            verify_terrain_edit(args.server.resolve(), root / f"{provider}-edit", provider)


if __name__ == "__main__":
    main()
