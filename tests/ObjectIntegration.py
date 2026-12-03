"""Order 005, Phase 1: runtime objects from authored definitions, overlap queries, containment, attachment and joints through the
real authoritative server, client protocol and checkpoint recovery."""

import argparse
import json
from pathlib import Path
import secrets
import tempfile
import time

from GameplayIntegration import Player, load, poll, pose, server

FIXTURE = Path(__file__).resolve().parent / "ObjectFixture"
OPTIONS = ["--region-size", "64", "--stream-radius", "1"]


def current(player, predicate, duration=25):
    def sample():
        state = player.state()
        return state if state and predicate(state) else None
    try:
        return poll(sample, duration=duration, process=player.process)
    except AssertionError as error:
        raise AssertionError(f"{error}. Last client state: {player.state()}") from error


class Operator:
    def __init__(self, player):
        self.player = player
        self.seq = 0

    def request(self, target):
        self.seq += 1
        self.player.commands(request=self.seq, target=target, name="fixture-operation")
        response = current(self.player, lambda state: state.get("resultSeq") == self.seq)
        assert response["resultOk"], response

    def published(self, key, wanted=None, duration=25):
        state = current(self.player, lambda s: key in s["application"] and (wanted is None or wanted(s["application"][key])), duration)
        return state["application"][key]


def runtime_entities(running):
    return int(running.diagnostics()["spatial"]["runtimeEntities"])


def wait_entities(running, count):
    poll(lambda: runtime_entities(running) == count, duration=25)


def verify(executable, root, provider):
    root.mkdir()
    secret = secrets.token_hex(24)
    accounts = root / "accounts.json"
    bob_secret = secrets.token_hex(24)
    accounts.write_text(json.dumps({"alice": {"secret": secret, "move": True, "request": True},
                                    "bob": {"secret": bob_secret, "move": True, "request": True}}), encoding="utf-8")

    with server(executable, root, "first", provider, accounts, 9, options=OPTIONS, fixture=FIXTURE) as running:
        alice_player = Player(running, root / "alice-first", "alice", secret, extra=["--client-fixture", FIXTURE])
        try:
            alice_player.active()
            alice = Operator(alice_player)

            # Objects are created from definitions, parts and all: the crate and the door each have a model part.
            alice.request("spawn-marker")
            alice.published("spawned")
            wait_entities(running, 11)

            # The crate was dropped from 3 m; it falls under physics and comes to rest on the ground (a 0.8 m cube).
            for _ in range(40):
                alice.request("query-marker")
                rest = alice.published("crate_y_mm")
                if 350 <= rest <= 450:
                    break
            assert 350 <= rest <= 450, rest

            application = alice_player.state()["application"]
            assert application["overlap_solid"] == 2, application      # the pallet inside the volume and the ground it touches, not the volume
            assert application["overlap_sensor"] == 3, application     # those two and the sensor volume
            assert application["overlap_box"] == 1, application        # the far pallet, found with a rotated box
            assert application["contents"] == 2, application           # the volume holds the pallet and touches the ground
            assert application["contains_inside"] == 1 and application["contains_outside"] == 0, application

            # Attachment: the load follows its moving carrier.
            alice.request("attach-marker")
            alice.published("attached", lambda value: value == 1)
            alice.request("move-marker")

            def carried(state):
                application = state["application"]
                return application.get("carrier_x_mm") is not None

            alice.request("report-marker")
            report = current(alice_player, lambda state: state["application"].get("reports") == 1)["application"]
            assert abs(report["load_x_mm"] - report["carrier_x_mm"]) < 150, report
            assert abs(report["load_y_mm"] - 7500) < 400, report

            # A hinge: the door sags on its pivot and rests against the joint limit.
            assert alice.published("joint_id") == 1

            def settled(state):
                application = state["application"]
                return application.get("joint_mrad") is not None

            def report_until(predicate):
                for _ in range(40):
                    alice.request("report-marker")
                    state = alice_player.state()["application"]
                    if predicate(state):
                        return state
                raise AssertionError(f"The hinge never settled: {alice_player.state()['application']}")

            state = report_until(lambda a: a.get("joint_live") == 1 and -560 <= a.get("joint_mrad", 0) <= -440)
            assert 3900 <= state["door_y_mm"] <= 4200, state

            # Articulation: a servo swings the hinge from its sag to a goal at a limited speed, not in one tick.
            alice.request("servo-marker")
            seen, deadline = [], time.time() + 25
            while time.time() < deadline:
                alice.request("report-marker")
                current_state = alice_player.state()["application"]
                seen.append(current_state.get("joint_mrad", -500))
                if current_state.get("servo_at_goal") == 1: break
            else:
                raise AssertionError(f"The servo never reached its goal: {seen[-5:]}")
            assert 380 <= seen[-1] <= 420, seen[-5:]
            assert any(-400 < value < 300 for value in seen), f"the servo must pass through intermediate angles, not jump: {seen}"

            # Private player state: replicated to its owner alone, never to another player.
            bob_player = Player(running, root / "bob-first", "bob", bob_secret)
            try:
                bob_player.active()
                bob = Operator(bob_player)
                alice.request("inventory-marker")
                mine = alice.published("my_inventory")
                assert mine == [10, 3, 11, 1], mine
                assert alice.published("my_stats") == [100.0, 42.5]
                assert "my_inventory" not in bob_player.state()["application"], bob_player.state()["application"]
                assert "server_only" not in alice_player.state()["application"]
                bob.request("inventory-marker")
                assert bob.published("my_inventory") == [10, 3, 11, 1]
                # A server script acting on another player's state.
                alice.request("grant-marker")
                assert bob.published("my_gift") == [777]
                assert "my_gift" not in alice_player.state()["application"]
                assert "my_gift" not in alice_player.state()["application"].keys()
                # Enumeration, definitions and general transforms.
                entities_before = runtime_entities(running)
                alice.request("census-marker")
                census = alice.published("census")
                app = alice_player.state()["application"]
                assert app["players"] == 2 and app["bob_online"] == 1 and app["bob_entity"] == 1, app
                assert app["definitions"] == 6 and app["entities"] >= 12, app
                assert app["moved_x_mm"] == 40000 and abs(app["moved_ry_mm"] - 1000) <= 1 and app["moved_sx_mm"] == 2000, app
                # Game plugins: the server plugin ran its lifecycle, tick and request hooks beside the authored behaviors.
                # Client presentation: decor made on the client from the replicated inventory; the server world is untouched.
                local = current(alice_player, lambda s: s.get("presentation", {}).get("decor") == 3)["presentation"]
                assert local["active"] and local["plugins"] == 2 and local["faults"] == 0, local
                assert runtime_entities(running) == entities_before, "client decor must not become server entities"
                # Runtime audio: the client plugin started a positioned looping voice and the mixer rendered it.
                assert local["voices"] == 1 and local["peak"] > 0.05, local
                # Cinematics: the client plugin started the intro sequence; it holds the camera and moves it along its path.
                def directing(s):
                    p = s.get("presentation", {})
                    return p.get("sequence", {}).get("playing") and p.get("cameraSeen") and p["cameraX"] > 10.5
                shown = current(alice_player, directing)["presentation"]
                assert shown["sequence"]["camera"] == "camera:main" and 10.0 <= shown["cameraX"] <= 30.0, shown
                assert shown["sequence"]["pendingEvents"] >= 1, shown
                environment = local["environment"]
                assert environment["enabled"] == 1 and environment["time_of_day"] == 18 and abs(environment["fog_density"] - 0.01) < 1e-9, environment
                alice_player.commands(resync=1)
                current(alice_player, lambda s: s.get("presentation", {}).get("decor") == 3)
                assert app["plugin_started"] == 1 and app["plugin_ticking"] == 1 and app["plugin_request"] == 1, app
            finally:
                bob_player.stop()

            # Destruction takes the object and its parts; the joint dies with its body but the beam stays.
            alice.request("destroy-marker")
            alice.published("destroyed")
            wait_entities(running, 7)
            alice.request("report-marker")
            report_until(lambda a: a.get("joint_live") == 0)
        finally:
            alice_player.stop()
        # The world checkpoints on the next tick boundary; stop cleanly so the checkpoint is written.
        assert running.stop() == 0

    # A restart keeps what was spawned (and attachments and joints with it), and destroyed objects stay gone.
    with server(executable, root, "second", provider, accounts, 9, options=OPTIONS, fixture=FIXTURE) as running:
        wait_entities(running, 7)
        again = Player(running, root / "alice-second", "alice", secret)
        try:
            again.active()
            restored = Operator(again).published("my_inventory")
            assert restored == [10, 3, 11, 1], restored
        finally:
            again.stop()
        assert running.stop() == 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--provider", choices=("memory", "sqlite", "rocksdb"), action="append")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.work) as directory:
        root = Path(directory).resolve()
        for provider in args.provider or ("sqlite",):
            try:
                verify(args.server.resolve(), root / provider, provider)
            except BaseException:
                for log in sorted((root / provider).glob("**/*.log")):
                    print("--- " + log.name, flush=True)
                    print(log.read_text(errors="replace")[-3000:], flush=True)
                raise
    print("Runtime objects, overlap queries, containment, attachment, joints and recovery passed.", flush=True)


if __name__ == "__main__":
    main()
