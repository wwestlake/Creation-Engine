"""Order 003, Step 13: the integrated terrain demonstration, end to end.

1. The running editor authors a geological terrain with the Terrain tool, bakes it into a scene and writes its terrain asset
   (`--build-terrain-demo`), with viewport captures.
2. The export fixture packages that terrain asset, the baked scene, a textured material graph asset and a FRust Pod into a game
   and exports it (`--verify-standalone-export --isolated-fixture --terrain-demo`).
3. The transferred Server runs the game with two clients. A console client walks a character across the terrain (collision against
   the baked ground, checked every tick against the volume's own height), sends typed terrain requests that a running FRust Pod
   handles through engine_terrain_raycast / engine_terrain_edit / engine_terrain_height, and sees the mesh and collision rebuilt;
   the edits survive a graceful restart.
4. The standalone Player runs the game locally, joins the Server as a desktop client, and joins it again as a VR client (simulated
   headset); each writes a capture of what it draws.
"""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import statistics
import subprocess
import time

from DeveloperApiIntegration import result, unused_port
from GameplayIntegration import FLAGS, load, poll, pose, set_commands
from StandaloneDistribution import app_ready, launch_api, material_ok, start, stop, working_set

TERRAIN_WORLD = "terrain-demo"
CLIENT = [None, []]   # the console test client: the unpackaged build of the server binary (a packaged server refuses --join)
PAD = (60.0, 62.0)


def editor_run(editor, args, root, env, timeout=420):
    done = subprocess.run([str(editor), *map(str, args)], cwd=root, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                          timeout=timeout, creationflags=FLAGS)
    return done.returncode


def mm(value):
    return value / 1000.0


class Console:
    """The independent console client: an authenticated gameplay client that writes its view to a file."""

    def __init__(self, server_exe, port, world, name, secret, root):
        root.mkdir(parents=True, exist_ok=True)
        self.name, self.root = name, root
        self.command, self.output = root / "commands.json", root / "client.json"
        self.log = (root / "client.log").open("w+b")
        self.process = subprocess.Popen(
            [str(server_exe), "--join", "127.0.0.1", "--gameplay-port", str(port), "--world", world, "--player", name,
             "--commands", str(self.command), "--client-output", str(self.output), *CLIENT[1]],
            env=dict(os.environ, DJEHUTI_GAMEPLAY_SECRET=secret), cwd=server_exe.parent, stdout=self.log, stderr=subprocess.STDOUT,
            creationflags=FLAGS)
        self.seq = 0

    def state(self):
        return load(self.output)

    def wait(self, predicate, what, duration=40):
        def sample():
            state = self.state()
            return state if state and predicate(state) else None
        sample.__name__ = what
        return poll(sample, duration=duration, process=self.process)

    def commands(self, **values):
        set_commands(self.command, **values)

    def request(self, target, args, allowed=True):
        self.seq += 1
        self.commands(request=self.seq, target=target, name="terrain", args=args, unchecked=not allowed)
        response = self.wait(lambda s, n=self.seq: s.get("resultSeq") == n, f"result of request {self.seq}")
        assert response["resultOk"] == allowed, response
        return response

    def stop(self):
        if self.process.poll() is None:
            self.commands(exit=True)
            try:
                self.process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.process.kill()
        if not self.log.closed:
            self.log.close()


def app(state):
    return state.get("application") or {}


def stand(state):
    """(character centre y, terrain height under it, x, z) in metres, all published by one tick of the Pod."""
    values = app(state)
    keys = ("ay", "ag", "ax", "az")
    if not all(key in values for key in keys) or values["ag"] < -900000:
        return None
    return tuple(mm(values[key]) for key in keys)


def terrain_surfaces(state):
    return [entry for entry in state.get("surfaces", []) if str(entry.get("name", "")).startswith("Terrain chunk")]


def signature(state):
    return {entry["entity"]: entry["bytes"] for entry in terrain_surfaces(state)}


def server_process(server_exe, root, port, credentials, stop_path, env, name):
    args = ["--data-dir", root / "server-data", "--gameplay-port", port, "--world", TERRAIN_WORLD, "--credentials", credentials,
            "--stop-file", stop_path, "--checkpoint-ticks", 90]
    log = (root / f"{name}.log").open("w+b")
    process = subprocess.Popen([str(server_exe), *map(str, args)], cwd=root, env=env, stdout=log, stderr=subprocess.STDOUT,
                               creationflags=FLAGS)
    return process, log


def jobs_of(api):
    return result(api, "runtime.inspect")["diagnostics"]["gameplay"]["jobs"]


def settle(api, delivered_at_least):
    def done():
        jobs = jobs_of(api)
        assert int(jobs["failed"]) == 0 and not jobs["fieldError"], jobs
        return jobs if int(jobs["delivered"]) >= delivered_at_least and not int(jobs["queued"]) and not int(jobs["running"]) else None
    return poll(done, duration=40)


def walk_to(console, target_x, target_z, samples, speed=500, tolerance=2.5, duration=120):
    """Walks with the movement inputs until the character is within `tolerance` metres of the target, recording each published tick."""
    last = {"x": 0, "z": 0}

    def arrived(state):
        here = stand(state)
        if here is None:
            return False
        samples.append(here)
        dx, dz = target_x - here[2], target_z - here[3]
        x = 0 if abs(dx) < tolerance else (speed if dx > 0 else -speed)
        z = 0 if abs(dz) < tolerance else (speed if dz > 0 else -speed)
        if (x, z) != (last["x"], last["z"]):
            console.commands(x=x, z=z)
            last.update(x=x, z=z)
        return x == 0 and z == 0
    try:
        return console.wait(arrived, f"walk to {target_x},{target_z}", duration=duration)
    except AssertionError as failure:
        track = [tuple(round(v, 2) for v in sample) for sample in samples[::max(1, len(samples) // 25)]]
        raise AssertionError(f"{failure}; (centre y, ground, x, z) along the way: {track}") from failure
    finally:
        console.commands(x=0, z=0)


def check_standing(samples, what):
    gaps = [here[0] - here[1] for here in samples]
    assert gaps, what
    low, high = min(gaps), max(gaps)
    # The character's centre rides above the ground it is on: a capsule of radius 0.3 and half height 0.9 rests 1.2 m up, and a
    # falling or ascending step shows as a larger gap for a moment. Through the floor would be negative.
    assert low > -0.3 and high < 2.5, (what, low, high)
    return low, high


def authoritative_phase(server_exe, root, credentials, keys, env, results):
    server_api, server_env = launch_api()
    env = dict(env, **{k: v for k, v in server_env.items() if k.startswith("DJEHUTI_DEV")})
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as binding:
        binding.bind(("127.0.0.1", 0))
        port = binding.getsockname()[1]
    stop_path = root / "server.stop"
    process, log = server_process(server_exe, root, port, credentials, stop_path, env, "server-run1")
    with ExitStack() as resources:
        resources.callback(stop, process)
        poll(server_api.discovery, duration=90, process=process)
        poll(lambda: result(server_api, "runtime.inspect").get("diagnostics", {}).get("gameplay", {}).get("port") == port,
             duration=90, process=process)
        material_ok(result(server_api, "runtime.inspect", {"include": ["materials"]}).get("diagnostics", {}).get("materials", {}), "server")
        alice = Console(CLIENT[0], port, TERRAIN_WORLD, "alice", keys["alice"], root / "alice")
        resources.callback(alice.stop)
        state = alice.wait(lambda s: s.get("state") == "active", "alice joins")
        # The Pod loaded the terrain's volume from the package, and the baked chunks streamed in.
        state = alice.wait(lambda s: app(s).get("loaded") == 1 and len(terrain_surfaces(s)) >= 8 and stand(s), "terrain loaded and streamed", 60)
        results["chunksSeenByClient"] = len(terrain_surfaces(state))
        spatial = result(server_api, "runtime.inspect")["diagnostics"]["gameplay"]["spatial"]
        assert not spatial["error"], spatial

        # --- Traversal: from the spawn pad up onto the hill, then down toward the valley. The character is a Jolt capsule
        # controlled by the server; every sample is one tick of the Pod comparing the capsule with the volume's own height.
        samples = []
        try:
            walk_to(alice, 96.0, PAD[1], samples)
            walk_to(alice, 96.0, 90.0, samples)
            here = walk_to(alice, 70.0, 100.0, samples)
        except AssertionError:
            if process.poll() is None:
                print("Server diagnostics at the failure:", json.dumps(result(server_api, "runtime.inspect")["diagnostics"]["gameplay"])[:3000], flush=True)
            else:
                print("The server exited with", process.returncode, flush=True)
            raise
        low, high = check_standing(samples, "traversal")
        grounds = [s[1] for s in samples]
        results["traversal"] = {"samples": len(samples), "groundRangeMetres": round(max(grounds) - min(grounds), 2),
                                "centreAboveGroundMin": round(low, 2), "centreAboveGroundMax": round(high, 2),
                                "pathMetres": round(sum(((a[2] - b[2]) ** 2 + (a[3] - b[3]) ** 2) ** 0.5 for a, b in zip(samples[1:], samples)), 1)}
        assert max(grounds) - min(grounds) > 3.0, results["traversal"]
        assert results["traversal"]["pathMetres"] > 40.0, results["traversal"]

        # A request is honoured only from a player within reach (8 m) of the entity it targets, the terrain director on the pad: come
        # back to it first.
        walk_to(alice, 63.0, 66.0, samples)

        # --- Authoritative modification: a typed request; the Pod finds the ground itself, edits the volume, the server
        # rebuilds the chunk meshes and their collision on workers, and the capsule standing there falls into the crater.
        here = stand(alice.state())
        before = alice.state()
        before_signature = signature(before)
        jobs_before = int(settle(server_api, 0)["delivered"])
        rejected_before = int(result(server_api, "runtime.inspect")["diagnostics"]["gameplay"]["rejected"])
        ground_before, centre_before = here[1], here[0]
        alice.request("terrain-director", [here[2], here[3], 5.0, 1])
        dug = alice.wait(lambda s: app(s).get("edits") == 1, "the dig is applied")
        settle(server_api, jobs_before + 1)
        fallen = alice.wait(lambda s: (stand(s) or (0, 0, 0, 0))[1] < ground_before - 1.0, "the ground under the character is lowered", 30)
        sunk = stand(fallen)
        # The collision follows the new mesh: the capsule comes to rest on the lowered ground, a standing height above it.
        rested = alice.wait(lambda s: stand(s) and -0.3 < stand(s)[0] - stand(s)[1] < 0.8 and stand(s)[0] < centre_before - 1.0, "the capsule rests on the rebuilt collision", 30)
        after_dig = stand(rested)
        changed = {entity for entity, size in signature(alice.state()).items() if before_signature.get(entity) != size}
        assert changed, "no chunk mesh changed on the client after the dig"
        jobs = jobs_of(server_api)
        assert int(jobs["delivered"]) > jobs_before and int(jobs["failed"]) == 0, jobs
        results["dig"] = {"groundBefore": round(ground_before, 2), "groundAfter": round(after_dig[1], 2),
                          "capsuleCentreBefore": round(centre_before, 2), "capsuleCentreAfter": round(after_dig[0], 2),
                          "chunkMeshesChangedOnClient": len(changed), "rebuildJobs": int(jobs["delivered"]) - jobs_before,
                          "rayHeightMetres": mm(app(dug).get("ray", 0))}
        assert abs(mm(app(dug)["ray"]) - ground_before) < 0.6, (app(dug).get("ray"), ground_before)
        dug_at = (here[2], here[3])
        crater_ground = after_dig[1]

        # --- A raise builds a mound. The Pod reports the ground height its ray found before each edit, so a second raise at the same
        # place reports the height the first one produced: the volume rose, and the client's meshes changed with it.
        edits = int(app(alice.state())["edits"])
        mound = (dug_at[0] + 6.0, dug_at[1])
        before_raise = signature(alice.state())
        alice.request("terrain-director", [mound[0], mound[1], 8.0, 0])
        alice.wait(lambda s: app(s).get("edits") == edits + 1, "the raise is applied")
        base_height = mm(app(alice.state())["ray"])
        settle(server_api, jobs_before + 2)
        alice.wait(lambda s: any(before_raise.get(e) != n for e, n in signature(s).items()), "the client's meshes change with the raise", 30)
        alice.request("terrain-director", [mound[0], mound[1], 8.0, 0])
        alice.wait(lambda s: app(s).get("edits") == edits + 2, "the second raise is applied")
        raised_height = mm(app(alice.state())["ray"])
        assert raised_height > base_height + 1.0, (base_height, raised_height)
        results["raise"] = {"groundBeforeRaise": round(base_height, 2), "groundAfterFirstRaise": round(raised_height, 2)}
        settle(server_api, jobs_before + 3)

        # --- The Pod validates what it is sent: out-of-range and wrongly typed requests change nothing and are counted.
        ground_now = stand(alice.state())
        delivered_before_refusals = int(jobs_of(server_api)["delivered"])
        refused = int(app(alice.state()).get("refused", 0))
        for index, args in enumerate([[dug_at[0], dug_at[1], 99.0, 1], [dug_at[0], dug_at[1], 5.0, 7], [dug_at[0], dug_at[1], 5.0, 1, 1],
                                      [3, dug_at[1], 5.0, 1], [4000.0, 4000.0, 5.0, 1]], start=1):
            alice.request("terrain-director", args)
            alice.wait(lambda s, n=refused + index: app(s).get("refused") == n, f"refusal {index} is counted")
        time.sleep(1.0)
        # (The character may still be settling, so the ground under it is compared only if it has not moved.)
        later = stand(alice.state())
        assert (abs(later[2] - ground_now[2]) > 0.05 or abs(later[3] - ground_now[3]) > 0.05 or abs(later[1] - ground_now[1]) < 0.01), "a refused request changed the ground"
        assert int(jobs_of(server_api)["delivered"]) == delivered_before_refusals, "a refused request rebuilt a chunk"
        results["refusals"] = 5
        # The engine itself refuses malformed argument lists before the Pod runs.
        rejected_mid = int(result(server_api, "runtime.inspect")["diagnostics"]["gameplay"]["rejected"])
        alice.request("terrain-director", [{"nested": 1}], allowed=False)
        assert int(result(server_api, "runtime.inspect")["diagnostics"]["gameplay"]["rejected"]) == rejected_mid + 1
        assert rejected_mid == rejected_before

        # A second dig for the persistence check, away from the first: both survive a restart.
        second = (dug_at[0] - 6.0, dug_at[1] + 6.0)
        alice.request("terrain-director", [second[0], second[1], 4.0, 1])
        alice.wait(lambda s: app(s).get("edits") == edits + 3, "the second dig is applied")
        second_ground_before = mm(app(alice.state())["ray"])
        settle(server_api, jobs_before + 4)
        time.sleep(1.5)
        final = alice.state()
        results["afterEdits"] = {"edits": app(final)["edits"], "signature": signature(final), "x": second[0], "z": second[1],
                                 "groundBeforeSecond": second_ground_before}

        # --- A joined desktop client sees the same terrain (the Player does, below); the console view is the proof here.
        results["serverWorkingSetMiB"] = round(working_set(process) / 1048576, 1)
        results["serverJobs"] = jobs_of(server_api)
        spatial = result(server_api, "runtime.inspect")["diagnostics"]["gameplay"]["spatial"]
        results["spatialGeometryMicrosMean"] = spatial.get("geometryMicros") or None
        alice.stop()
        stop_path.touch()
        assert process.wait(timeout=60) == 0
    log.close()
    stop_path.unlink()
    return env


def restart_phase(server_exe, player, root, credentials, keys, env, results, artifacts, templates_ok):
    server_api, server_env = launch_api()
    env = dict(env, **{k: v for k, v in server_env.items() if k.startswith("DJEHUTI_DEV")})
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as binding:
        binding.bind(("127.0.0.1", 0))
        port = binding.getsockname()[1]
    stop_path = root / "server2.stop"
    process, log = server_process(server_exe, root, port, credentials, stop_path, env, "server-run2")
    with ExitStack() as resources:
        resources.callback(stop, process)
        poll(server_api.discovery, duration=90, process=process)
        poll(lambda: result(server_api, "runtime.inspect").get("diagnostics", {}).get("gameplay", {}).get("port") == port, duration=90, process=process)
        alice = Console(CLIENT[0], port, TERRAIN_WORLD, "alice", keys["alice"], root / "alice-restart")
        resources.callback(alice.stop)
        after = results["afterEdits"]
        state = alice.wait(lambda s: app(s).get("loaded") == 1 and len(terrain_surfaces(s)) >= 8 and stand(s), "restarted world streams the terrain", 70)
        # The geometry came back from the checkpoint with both digs in it...
        restored = signature(state)
        same = sum(1 for entity, size in after["signature"].items() if restored.get(entity) == size)
        assert same == len(after["signature"]) and len(restored) >= len(after["signature"]), (same, len(after["signature"]), len(restored))
        # ... and the volume the Pod edits agrees with it: its height at the second dig is the dug height, not the baked one.
        ground_after = poll(lambda: stand(alice.state()) and stand(alice.state())[1], duration=20)
        alice.request("terrain-director", [after["x"], after["z"], 4.0, 0])   # a raise there sees the dug ground: the ray starts from the volume
        alice.wait(lambda s: app(s).get("edits", 0) >= 1, "an edit after the restart is applied")
        results["restart"] = {"chunkMeshesRestored": same, "editsRecovered": int(app(alice.state()).get("edits", 0))}
        results["playerRestartGround"] = ground_after
        # The edit log persisted: the Pod's volume replayed the earlier edits, so the ray at the second dig's site hit ground that
        # was already lowered, well under the baked ground there. The baked height at that site is what the first run measured.
        assert mm(app(alice.state()).get("ray", 0)) < after["groundBeforeSecond"] - 1.0, (app(alice.state()).get("ray"), after)
        alice.stop()
        stop_path.touch()
        assert process.wait(timeout=60) == 0
    log.close()
    stop_path.unlink()


def request_capture(output, name, timeout=40):
    target = output.with_name(name + ".png")
    target.unlink(missing_ok=True)
    request = output.with_name("capture.request")
    request.write_text(name, encoding="utf-8")
    poll(lambda: target.exists() and target.stat().st_size > 1000, duration=timeout)
    return target


def player_phase(player, server_exe, root, artifacts, results):
    """The standalone Player: locally, then joined to the Server as a desktop client and as a (simulated) VR client."""
    # --- Local: the Player runs the game itself (local authority) in its own window.
    output, shutdown = root / "player-local.json", root / "player-local.exit"
    api, env = launch_api()
    started = time.monotonic()
    process = start(player, ["--data-dir", root / "player-local-data", "--client-output", output, "--stop-file", shutdown], root, env)
    try:
        report = poll(lambda: app_ready(output, "local"), duration=120, process=process)
        results["playerLocalStartMs"] = round((time.monotonic() - started) * 1000, 1)
        poll(lambda: load(output).get("local", {}).get("generatedMeshes", 0) >= 8, duration=60, process=process)
        poll(lambda: load(output).get("local", {}).get("installedMaterials", {}).get("materials", 0) > 0, duration=30, process=process)
        material_ok(load(output)["local"]["materials"], "player runtime")
        material_ok(load(output)["local"]["installedMaterials"], "player viewport")
        time.sleep(2.0)
        shot = request_capture(output, "player-local")
        assert shot.parent == artifacts and shot.stat().st_size > 1000   # the capture is written beside the client output, in the artifacts folder
        results["playerLocal"] = {"generatedMeshes": load(output)["local"]["generatedMeshes"], "workingSetMiB": round(working_set(process) / 1048576, 1)}
        shutdown.touch()
        assert process.wait(timeout=30) == 0
    finally:
        stop(process)


def joined_players(player, server_exe, root, credentials, keys, env, artifacts, results):
    server_api, server_env = launch_api()
    env = dict(env, **{k: v for k, v in server_env.items() if k.startswith("DJEHUTI_DEV")})
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as binding:
        binding.bind(("127.0.0.1", 0))
        port = binding.getsockname()[1]
    stop_path = root / "server3.stop"
    process, log = server_process(server_exe, root, port, credentials, stop_path, env, "server-run3")
    with ExitStack() as resources:
        resources.callback(stop, process)
        poll(server_api.discovery, duration=90, process=process)
        poll(lambda: result(server_api, "runtime.inspect").get("diagnostics", {}).get("gameplay", {}).get("port") == port, duration=90, process=process)

        def join(name, vr):
            api, client_env = launch_api()
            client_env.update(DJEHUTI_GAMEPLAY_SECRET=keys[name], DJEHUTI_DEV_VR_FIXTURE="1")
            output = root / f"{name}-player.json"
            command = ["--data-dir", root / f"user-{name}", "--join", "127.0.0.1", "--world", TERRAIN_WORLD, "--gameplay-port", port,
                       "--player", name, "--client-output", output]
            if vr:
                command.append("--vr-sim")
            handle = start(player, command, root, client_env)
            resources.callback(stop, handle)
            state = poll(lambda: app_ready(output, "active"), duration=90, process=handle)
            return api, output, handle, state

        # Desktop client: sees the streamed terrain with its material, and a capture of the view.
        desktop_api, desktop_out, desktop, state = join("alice", False)
        poll(lambda: load(desktop_out).get("generatedMeshes", 0) >= 8, duration=60, process=desktop)
        poll(lambda: load(desktop_out).get("installedMaterials", {}).get("materials", 0) > 0, duration=30, process=desktop)
        material_ok(load(desktop_out)["installedMaterials"], "joined desktop client")
        time.sleep(2.0)
        shot = request_capture(desktop_out, "player-desktop-joined")
        assert shot.parent == artifacts and shot.stat().st_size > 1000   # the capture is written beside the client output, in the artifacts folder
        results["desktopClient"] = {"generatedMeshes": load(desktop_out)["generatedMeshes"]}

        # VR client (simulated headset): the thumbstick walks the capsule over the terrain through the real VR input path.
        vr_api, vr_out, vr, vr_state = join("bob", True)
        poll(lambda: load(vr_out).get("vr", {}).get("frames", 0) > 1, duration=60, process=vr)
        poll(lambda: load(vr_out).get("generatedMeshes", 0) >= 8, duration=60, process=vr)
        identity = vr_state["entity"]
        start_pose = poll(lambda: pose(load(vr_out), identity) or None, duration=20, process=vr)
        sent = result(vr_api, "vr.input", {"action": "sample", "left": [0, 1.5, 0, 0, 0, 0, 1], "leftY": 0.9})
        assert sent["handled"]
        def walked():
            p = pose(load(vr_out), identity)
            return p if p and ((p[0] - start_pose[0]) ** 2 + (p[2] - start_pose[2]) ** 2) ** 0.5 > 6.0 else None
        moved = poll(walked, duration=40, process=vr)
        time.sleep(1.0)
        shot = request_capture(vr_out, "player-vr-simulated")
        assert shot.parent == artifacts and shot.stat().st_size > 1000   # the capture is written beside the client output, in the artifacts folder
        result(vr_api, "vr.input", {"action": "sample"})
        results["vrClient"] = {"frames": load(vr_out)["vr"]["frames"], "presentation": load(vr_out)["vr"].get("presentation"),
                               "walkedMetres": round(((moved[0] - start_pose[0]) ** 2 + (moved[2] - start_pose[2]) ** 2) ** 0.5, 1),
                               "generatedMeshes": load(vr_out)["generatedMeshes"]}
        stop(vr)
        stop(desktop)
        stop_path.touch()
        assert process.wait(timeout=60) == 0
    log.close()


def main(editor, templates, work):
    artifacts = work / "terrain-demo"
    if artifacts.exists():
        shutil.rmtree(artifacts)
    artifacts.mkdir(parents=True)
    results = {}
    env = dict(os.environ, DJEHUTI_DEV_TERRAIN_FIXTURE="1", DJEHUTI_DEV_EXPORT_FIXTURE="1")
    authored = artifacts / "authored"

    print("Authoring the terrain in the running editor", flush=True)
    began = time.monotonic()
    code = editor_run(editor, ["--build-terrain-demo", authored], artifacts, env)
    report = load(authored / "demo.json")
    failed = [c for c in report.get("checks", []) if not c["ok"]]
    assert code == 0 and report.get("ok") and not failed, (code, failed, report.get("facts"))
    results["editor"] = {"seconds": round(time.monotonic() - began, 1), "checks": len(report["checks"]), "captures": report["captures"],
                         "bake": report["facts"]["bake"], "heights": report["facts"]["heights"], "sceneBytes": report["facts"]["sceneBytes"],
                         "terrainAssetBytes": report["facts"]["terrainAssetBytes"]}

    print("Exporting the game", flush=True)
    stage, info = artifacts / "export", artifacts / "export.json"
    code = editor_run(editor, ["--verify-standalone-export", "--isolated-fixture", "--terrain-demo", authored, "--output", stage, "--templates", templates,
                               "--profile", "verify-combined", "--result", info], artifacts, env, timeout=420)
    exported = load(info)
    assert code == 0 and exported.get("ok"), (code, exported)
    results["export"] = {key: exported[key] for key in ("elapsedMs", "packageBytes", "resourceBytes", "runtimeBytes", "archiveBytes") if key in exported}
    client = stage / "client"
    player, server_exe = client / "DjehutiGamePlayer.exe", stage / "server" / "CreationEngineServer.exe"
    assert player.is_file() and server_exe.is_file()

    CLIENT[0] = editor.parents[2] / "CreationEngineServer_artefacts" / editor.parent.name / "CreationEngineServer.exe"
    assert CLIENT[0].is_file(), CLIENT[0]
    manifest = load(stage / "server" / "game-package.json")
    CLIENT[1] = ["--game-application", manifest["profile"]["applicationId"], "--game-version", manifest["profile"]["version"],
                 "--game-content", manifest["contentId"]]
    credentials = artifacts / "credentials.json"
    keys = {name: secrets.token_hex(24) for name in ("alice", "bob")}
    credentials.write_text(json.dumps({name: {"secret": value, "move": True, "request": name == "alice"} for name, value in keys.items()}), encoding="utf-8")
    base = dict(os.environ)

    print("Server run 1: traversal, collision, authoritative edits", flush=True)
    authoritative_phase(server_exe, artifacts, credentials, keys, base, results)
    print("Server run 2: the edits survive a restart", flush=True)
    restart_phase(server_exe, player, artifacts, credentials, keys, base, results, artifacts, True)
    print("The standalone Player, locally", flush=True)
    player_phase(player, server_exe, artifacts, artifacts, results)
    print("The standalone Player, joined as desktop and VR clients", flush=True)
    joined_players(player, server_exe, artifacts, credentials, keys, base, artifacts, results)

    results.pop("afterEdits", None)
    (artifacts / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print("Terrain demonstration results", json.dumps(results), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--templates", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    main(args.editor.resolve(), args.templates.resolve(), args.work.resolve())
