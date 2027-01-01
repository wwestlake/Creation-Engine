"""Verify the Engine's stereo software fixture through two independent game clients."""

import argparse
from contextlib import ExitStack
import json
import math
import os
from pathlib import Path
import secrets
import statistics
import subprocess
import tempfile
import time

from DeveloperApiIntegration import Client, host, result, unused_port
from GameUiIntegration import instance, ui, value
from GameplayIntegration import client_args, load, poll, pose, server


class Desktop:
    def __init__(self, editor, running, root, name, secret, vr_option=None):
        label = f"{name}-{vr_option.lstrip('-') if vr_option else 'desktop'}"
        self.output = root / f"{label}.json"
        self.log = (root / f"{label}.log").open("wb")
        port = unused_port()
        control = secrets.token_hex(32)
        self.api = Client(f"http://127.0.0.1:{port}", control)
        env = dict(os.environ, DJEHUTI_GAMEPLAY_SECRET=secret, DJEHUTI_DEV_ENABLE="1",
                   DJEHUTI_DEV_PORT=str(port), DJEHUTI_DEV_READ_TOKEN=secrets.token_hex(32),
                   DJEHUTI_DEV_CONTROL_TOKEN=control, DJEHUTI_DEV_GAME_UI_FIXTURE="1",
                   DJEHUTI_DEV_VR_FIXTURE="1")
        options = [vr_option] if vr_option else []
        self.process = subprocess.Popen(
            [str(editor), *map(str, client_args(running, name)), "--ui-fixture",
             "--client-output", str(self.output), *options], cwd=editor.parent, env=env,
            stdout=self.log, stderr=subprocess.STDOUT)

    def state(self):
        return load(self.output)

    def ready(self):
        return poll(lambda: (data if (data := self.state()).get("state") == "active"
                             and data.get("gameUi", {}).get("callbacks") else None),
                    duration=50, process=self.process)

    def sample(self, **kwargs):
        send(self.api, **kwargs)

    def stop(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait(timeout=15)
        self.log.close()


def send(control, **kwargs):
    command = {"action": "sample", **kwargs}
    assert result(control, "vr.input", command)["handled"], command


def aimed(x, y, z, pitch=0, yaw=0):
    sp, cp = math.sin(math.radians(pitch)/2), math.cos(math.radians(pitch)/2)
    sy, cy = math.sin(math.radians(yaw)/2), math.cos(math.radians(yaw)/2)
    return [x, y, z, cy*sp, sy*cp, -sy*sp, cy*cp]


def get_vr(control, ui=False):
    # The default report is a compact summary; telemetry (eye passes, eye sizes, timing) needs detail "full", the UI tree needs include ui.
    return result(control, "vr.inspect", {"detail": "full", **({"include": ["ui"]} if ui else {})})


def receipt(client, action, old):
    def latest():
        report = client.state().get("vrResult") or {}
        return report if report.get("action") == action and report.get("seq", 0) > old else None
    return poll(latest, duration=12, process=client.process)


def local(executable, root):
    client_port = unused_port()
    with host(executable, root, "editor", env_overrides={
        "DJEHUTI_DEV_RUNTIME_CLIENT_PORT": str(client_port), "DJEHUTI_DEV_GAME_UI_FIXTURE": "1",
        "DJEHUTI_DEV_VR_FIXTURE": "1",
        "DJEHUTI_DEV_RUNTIME_FIXTURE": str(Path(__file__).resolve().parent / "GameUiFixture"),
    }) as (_, _, env, _):
        control = Client(f"http://127.0.0.1:{client_port}", env["DJEHUTI_DEV_CONTROL_TOKEN"])
        for _ in range(2):
            result(control, "runtime.start", {"source": "fixture"})
            def ready():
                report = get_vr(control)
                return report if report.get("frames", 0) >= 2 and report.get("headTracked") else None
            report = poll(ready, duration=35)
            assert report["simulated"] and report["presentation"] == "vr", report
            assert report["frames"]*2 == report.get("eyePasses"), report
            assert report["leftEye"]["width"] == report["rightEye"]["width"] == 512
            assert report["leftEye"]["frustum"] != report["rightEye"]["frustum"]
            target = aimed(-.65,1.65,0)
            send(control, right=target)
            poll(lambda: get_vr(control).get("rightTracked"))
            send(control, right=target, rightSelect=True)
            poll(lambda: get_vr(control)["actions"][1]["select"])
            send(control, right=target)
            poll(lambda: value(ui(control), "world", "signal", "text") == "Input received", duration=10)

            # Open the existing modal through its floating screen canvas.
            target = aimed(-.525+1.05*(151/800),1.7+.2953125-0.590625*(163/450),0)
            send(control, right=target, rightSelect=True)
            poll(lambda: get_vr(control)["actions"][1]["select"])
            send(control, right=target)
            poll(lambda: instance(ui(control), "settings"), duration=10)

            text_input = aimed(-.525+1.05*(323/800),1.7+.2953125-0.590625*(150/450),0)
            send(control, right=text_input, rightSelect=True)
            poll(lambda: ui(control)["virtualKeyboard"], duration=10)
            send(control, right=text_input)
            poll(lambda: not get_vr(control)["actions"][1]["select"])
            key = aimed(-.48+.96*(38/640),1.7-.34-.3675*(29/245),0)
            send(control, right=key, rightSelect=True)
            poll(lambda: get_vr(control)["actions"][1]["select"])
            send(control, right=key)
            poll(lambda: value(ui(control), "settings", "name", "text") == "Player1", duration=10)

            # Right stick scrolls the active list without changing the camera.
            list_ray = aimed(-.525+1.05*(380/800),1.7+.2953125-0.590625*(275/450),0)
            send(control, right=list_ray, rightY=-1)
            time.sleep(.25)
            list_top = aimed(-.525+1.05*(380/800),1.7+.2953125-0.590625*(236/450),0)
            send(control, right=list_top, rightSelect=True)
            poll(lambda: get_vr(control)["actions"][1]["select"])
            send(control, right=list_top)
            poll(lambda: (value(ui(control), "settings", "rows", "selectedIndex") or 0) > 0, duration=10)
            send(control, lost=True)
            poll(lambda: not get_vr(control)["headTracked"])
            send(control, head=aimed(.3,1.62,.4), resetSpace=True)
            poll(lambda: get_vr(control)["headTracked"])
            result(control, "runtime.stop")
            stopped = ui(control)
            assert not stopped["instances"] and stopped["resources"]["worldBytes"] == 0, stopped


def remote(server_exe, editor, root):
    root.mkdir()
    keys = {name: secrets.token_hex(24) for name in ("alice", "bob")}
    accounts = root / "accounts.json"
    accounts.write_text(json.dumps({name: {"secret": token, "move": True, "request": name == "alice"}
                                    for name, token in keys.items()}), encoding="utf-8")
    fixture = Path(__file__).resolve().parent / "VrGameplayFixture"
    with server(server_exe, root, "server", "memory", accounts, 30,
                options=["--vr-fixture","--region-size","4","--stream-radius","1"], fixture=fixture) as running, ExitStack() as stack:
        def launch(name, option=None):
            client = Desktop(editor, running, root, name, keys[name], option)
            stack.callback(client.stop)
            return client

        alice = launch("alice", "--vr-sim")
        immersive = alice.ready()
        entity = immersive["entity"]
        assert instance(immersive["gameUi"],"hud")["vrAttachment"] == "player", immersive["gameUi"]
        assert instance(immersive["gameUi"],"wrist")["vrAttachment"] == "left", immersive["gameUi"]
        bob = launch("bob")
        desktop = bob.ready()
        assert desktop["vr"]["presentation"] == "desktop", desktop
        assert not result(bob.api, "vr.input", {"action": "sample"})["handled"]
        assert not pose(alice.state(), "cold") and not pose(bob.state(), "cold")
        # Interest is decided by each client's first keyframe, which can arrive just after ready().
        poll(lambda: pose(alice.state(), "left-region") and pose(bob.state(), "right-region"))
        assert not pose(bob.state(), "left-region") and not pose(alice.state(), "right-region")
        poll(lambda: get_vr(alice.api)["frames"] >= 3, duration=35)
        initial = pose(alice.state(), entity)
        ray = aimed(0, .46, 0, yaw=-90)
        started = time.monotonic()
        alice.sample(right=ray)
        poll(lambda: alice.state().get("vr", {}).get("rightTracked"))
        poll(lambda: any(player["entity"] == entity and player["tracking"].get("rightAim")
                         for player in bob.state().get("vrPlayers", [])))
        peer_latency = round((time.monotonic()-started)*1000, 1)
        started = time.monotonic()
        alice.sample(right=ray, rightSelect=True)
        selected = receipt(alice, "select", 0)
        elapsed = round((time.monotonic()-started)*1000, 1)
        assert selected["ok"] and selected["target"] == "shared", selected
        poll(lambda: alice.state().get("gameUi",{}).get("callbacks",0) > immersive["gameUi"]["callbacks"])
        # One select is two game requests: vr.activate (the press on the surface) and vr.select (the selection toggle).
        poll(lambda: (bob.state().get("application") or {}).get("total") == 2)
        poll(lambda: alice.state().get("generatedMeshes", 0) > 0, duration=30)
        alice.sample(right=ray)
        time.sleep(.25)

        alice.sample(right=ray, rightGrab=True)
        grabbed = receipt(alice, "grab", selected["seq"])
        assert grabbed["ok"] and grabbed["target"] == "shared", grabbed
        position = pose(bob.state(), "shared")
        started = time.monotonic()
        alice.sample(right=aimed(0, .98, 0, yaw=-90), rightGrab=True)
        poll(lambda: pose(bob.state(), "shared")[1] > position[1]+.15, duration=8)
        physics_latency = round((time.monotonic()-started)*1000, 1)
        alice.sample(right=aimed(0, .98, 0, yaw=-90))        # release without moving the hand: no throw
        released = receipt(alice, "release", grabbed["seq"])
        assert released["ok"], released

        time.sleep(.25)
        body = pose(alice.state(), "shared")
        for _ in range(40):                                   # let the released body come to rest before reaching for it
            time.sleep(.1)
            settled = pose(alice.state(), "shared")
            if max(abs(settled[i]-body[i]) for i in range(3)) < .002:
                break
            body = settled
        anchor = pose(alice.state(), entity)
        near_hand = aimed(*(body[i]-anchor[i] for i in range(3)))
        away = aimed(0, .9, 0, yaw=90)
        alice.sample(right=away, rightGrip=near_hand, rightGrab=True)
        try:
            close_grab = receipt(alice, "grab", released["seq"])
        except AssertionError:
            print("DEBUG body", body, "anchor", anchor, "vrResult", alice.state().get("vrResult"), "released", released)
            print("DEBUG inspect", json.dumps(get_vr(alice.api)["actions"][1:])[:1500])
            raise
        assert close_grab["ok"] and close_grab["target"] == "shared", close_grab
        alice.sample(right=away, rightGrip=near_hand)
        released = receipt(alice, "release", close_grab["seq"])
        time.sleep(.15)
        # Teleport is aim-and-release: holding the button shows the arc (valid or not), releasing over a valid landing goes.
        invalid = aimed(0, 1.2, 0, pitch=35)
        alice.sample(right=invalid, rightPrimary=True)
        aiming = poll(lambda: next((a for a in get_vr(alice.api)["actions"][1:] if a["teleportAiming"]), None), duration=5)
        assert not aiming["teleportValid"], aiming            # the arc does not reach the floor: no landing
        alice.sample(right=invalid)                           # released over an invalid landing: nothing is requested
        time.sleep(.25)
        landing = aimed(0, 1.2, 0, pitch=-55)
        alice.sample(right=landing, rightPrimary=True)
        aiming = poll(lambda: next((a for a in get_vr(alice.api)["actions"][1:] if a["teleportAiming"] and a["teleportValid"]), None), duration=5)
        alice.sample(right=landing)                           # release over the valid landing
        teleported = receipt(alice, "teleport", released["seq"])
        assert teleported["ok"], teleported
        poll(lambda: abs(pose(bob.state(), entity)[2]-initial[2]) > .35, duration=10)

        before_move = pose(alice.state(), entity)[2]
        alice.sample(left=aimed(0, 1.0, 0), leftY=1.0)
        poll(lambda: abs(pose(alice.state(), entity)[2]-before_move) > .20, duration=10)
        alice.sample(right=aimed(0,1,0), rightX=.9)
        poll(lambda: abs(get_vr(alice.api)["yaw"]) > .3, duration=10)
        alice.sample(lost=True)
        poll(lambda: not alice.state()["vr"]["headTracked"])
        poll(lambda: not bob.state().get("vrPlayers"))
        alice.sample()

        old_bob = desktop["entity"]
        bob.stop()
        poll(lambda: len(running.diagnostics()["clients"]) == 1)
        poll(lambda: not pose(alice.state(), old_bob))   # the disconnected player is despawned for the VR client; the entity returns on rejoin
        fallback = launch("bob", "--vr")
        assert fallback.ready()["entity"] == old_bob
        def discover():
            vr = get_vr(fallback.api)
            # A headset that is connected but not worn leaves the session ready: the runtime is found and nothing is presented yet.
            return vr if vr.get("error") or vr.get("presentation") == "vr" or (vr.get("runtimeDiscovered") and vr.get("session") == "ready") else None
        detected = poll(discover, duration=22)
        if detected["presentation"] != "vr" and not detected["error"]:
            assert detected["runtimeDiscovered"] and not detected["simulated"], detected
            print("Physical OpenXR session ready, headset not presenting:", detected["runtime"], detected["referenceSpace"], flush=True)
        elif detected["error"]:
            assert detected["presentation"] == "desktop" and not detected["simulated"], detected
            print("Physical OpenXR probe", detected["runtime"], detected["error"], flush=True)
        fallback.stop()
        poll(lambda: len(running.diagnostics()["clients"]) == 1)
        blocked = launch("bob", "--vr-sim")
        assert blocked.ready()["entity"] == old_bob
        poll(lambda: get_vr(blocked.api)["headTracked"], duration=15)
        blocked.sample(right=aimed(0,1.2,0,pitch=-55), rightPrimary=True)
        poll(lambda: any(a["teleportAiming"] for a in get_vr(blocked.api)["actions"][1:]), duration=5)   # the press is seen
        blocked.sample(right=aimed(0,1.2,0,pitch=-55))
        denied = receipt(blocked, "teleport", 0)
        assert not denied["ok"], denied
        assert alice.state()["state"] == "active"

        rows = []
        for _ in range(8):
            rows.append(get_vr(alice.api, ui=True))
            time.sleep(.1)
        metrics = {key: round(statistics.median(row[key] for row in rows), 2)
                   for key in ("prepareUs","submitUs","gpuUs","processUs","displayPeriodMs")}
        metrics.update({"frames":rows[-1]["frames"],"missed":rows[-1]["missed"],
                        "selectEndToEndMs":elapsed,"peerPoseObservationMs":peer_latency,
                        "physicsObservationMs":physics_latency,"uiBytes":rows[-1]["ui"]["resources"]["worldBytes"]})
        assert rows[-1]["frames"] > rows[0]["frames"], rows[-1]
        print("VR software fixture metrics", json.dumps(metrics), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vr-gameplay-", dir=args.work) as temporary:
        workspace = Path(temporary)
        local(args.editor.resolve(), workspace)
        remote(args.server.resolve(), args.editor.resolve(), workspace / "mixed")
