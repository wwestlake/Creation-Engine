"""Export the authored deployment lab and run the transferred distribution without VFS."""

import argparse
from contextlib import ExitStack
import ctypes
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import secrets
import shutil
import socket
import stat
import subprocess
import tempfile
import time
from zipfile import ZipFile

from DeveloperApiIntegration import Client, result, unused_port
from GameplayIntegration import FLAGS, load, poll, pose


def start(executable, args, cwd, env):
    return subprocess.Popen([str(executable), *map(str, args)], cwd=cwd, env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=FLAGS)


def stop(process):
    if process.poll() is None:
        process.kill()
        process.wait(timeout=15)


def launch_api():
    port = unused_port()
    control = secrets.token_hex(32)
    return (Client(f"http://127.0.0.1:{port}", control),
            dict(os.environ, DJEHUTI_DEV_ENABLE="1", DJEHUTI_DEV_PORT=str(port),
                 DJEHUTI_DEV_READ_TOKEN=secrets.token_hex(32), DJEHUTI_DEV_CONTROL_TOKEN=control))


def command(executable, args, cwd, env, expected):
    # The Suite service can inherit an editor process's output handles.
    quiet = os.name=="nt" and executable.name=="DjehutiEngineEditor.exe"
    sink = subprocess.DEVNULL if quiet else subprocess.PIPE
    done = subprocess.run([str(executable), *map(str, args)], cwd=cwd, env=env,
                          stdout=sink,stderr=sink,text=True,timeout=240 if quiet else 90,creationflags=FLAGS)
    assert done.returncode == expected, (done.returncode,(done.stdout or "")[-3000:],(done.stderr or "")[-3000:],
        load(Path(args[args.index("--result")+1])) if "--result" in args else {})
    return done


def snapshot(directory):
    return {str(path.relative_to(directory)): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in directory.rglob("*") if path.is_file()}


def working_set(process):
    if os.name!="nt":
        return 0
    class Counters(ctypes.Structure):
        _fields_=[("size",ctypes.c_ulong),("faults",ctypes.c_ulong),
                  ("peak",ctypes.c_size_t),("working",ctypes.c_size_t)]+[
                      (f"unused_{i}",ctypes.c_size_t) for i in range(6)]
    counters=Counters()
    counters.size=ctypes.sizeof(counters)
    handle=ctypes.c_void_p(int(process._handle))
    return counters.working if ctypes.windll.psapi.GetProcessMemoryInfo(
        handle,ctypes.byref(counters),counters.size) else 0


def app_ready(path, mode):
    data = load(path)
    if data.get("state") in {"error", "rejected"}:
        raise AssertionError(data)
    return data if data.get("state") == mode else None


def material_ok(report, what):
    """The exported lab material (a triplanar graph over two texture assets) loaded with its textures and no problems."""
    assert report.get("usable") == 1 and report.get("failed") == 0 and not report.get("problems"), (what, report)


def local(player, root):
    output, shutdown = root / "player.json", root / "exit.txt"
    api, env = launch_api()
    args = ["--data-dir", root / "user", "--client-output", output, "--stop-file", shutdown]
    started=time.monotonic()
    process = start(player,args,root,env)
    try:
        report=poll(lambda: app_ready(output,"menu"),duration=55,process=process)
        startup_ms=(time.monotonic()-started)*1000
        assert report["gameUi"]["instances"][0]["id"]=="main-menu", report
        ui=report["gameUi"]
        width,height=ui["viewportWidth"],ui["viewportHeight"]
        scale=min(width/800,height/450)
        api.submit("ui.input",{"action":"click","x":(width-800*scale)/2+270*scale,
                               "y":(height-450*scale)/2+193*scale},secrets.token_hex(16))
        report=poll(lambda: app_ready(output,"local"),duration=45,process=process)
        assert report["local"]["tick"]>=0, report
        poll(lambda: load(output).get("local",{}).get("generatedMeshes",0)>0,duration=25,process=process)
        # The material graph came out of the package, not a development filesystem: the runner loaded and compiled it, and the
        # viewport installed it with its textures.
        poll(lambda: load(output).get("local",{}).get("installedMaterials",{}).get("materials",0)>0,duration=25,process=process)
        material_ok(load(output)["local"]["materials"], "player runtime")
        material_ok(load(output)["local"]["installedMaterials"], "player viewport")
        assert any((root / "user" / "cache").glob("*/packs/*/pack.json")), "The authored asset pack was not materialized."
        revision_before=int(load(output)["local"]["gameplay"]["revision"])
        metrics={"startupMs":round(startup_ms,1),"loadMs":round(report["loadMs"],1),
                 "playerWorkingSetBytes":working_set(process)}
        shutdown.touch()
        assert process.wait(timeout=20)==0
    finally:
        stop(process)
    shutdown.unlink()
    output.unlink()
    process=start(player,[*args,"--play"],root,env)
    try:
        restored=poll(lambda: app_ready(output,"local"),duration=45,process=process)
        assert int(restored["local"]["gameplay"]["revision"])>=revision_before
        metrics["restoreMs"]=round(restored["loadMs"],1)
        shutdown.touch()
        assert process.wait(timeout=20)==0
    finally:
        stop(process)
    shutdown.unlink()
    output.unlink()
    process = start(player, [*args, "--play"], root, env)
    try:
        def committed_revision():
            report = app_ready(output, "local")
            if report:
                revision = int(report["local"]["gameplay"]["revision"])
                return revision if revision > revision_before else None
            return None

        revision_at_exit = poll(committed_revision, duration=35, process=process)
        process.kill()
        process.wait(timeout=15)
        output.unlink()
    finally:
        stop(process)
    process = start(player, [*args, "--play"], root, env)
    try:
        recovered = poll(lambda: app_ready(output, "local"), duration=45, process=process)
        assert int(recovered["local"]["gameplay"]["revision"]) >= revision_at_exit, recovered
        shutdown.touch()
        assert process.wait(timeout=20) == 0
    finally:
        stop(process)
    return metrics


def multiplayer(player,server,root):
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as listener:
        listener.bind(("127.0.0.1",0))
        port=listener.getsockname()[1]
    credentials=root / "credentials.json"
    keys={name:secrets.token_hex(24) for name in ("alice","bob")}
    credentials.write_text(json.dumps({name:{"secret":token,"move":True,"request":name=="alice"}
                                       for name,token in keys.items()}),encoding="utf-8")
    stop_path=root / "server.stop"
    server_api, env=launch_api()
    args=["--data-dir",root / "server-data","--gameplay-port",port,"--world","lab",
          "--credentials",credentials,"--stop-file",stop_path]
    begun=time.monotonic()
    active=start(server,args,root,env)
    with ExitStack() as resources:
        resources.callback(stop,active)
        poll(server_api.discovery,duration=60,process=active)
        def ready():
            diagnostics=result(server_api,"runtime.inspect").get("diagnostics",{}).get("gameplay",{})
            return diagnostics if diagnostics.get("port")==port else None
        poll(ready,duration=60,process=active)
        material_ok(result(server_api,"runtime.inspect",{"include":["materials"]}).get("diagnostics",{}).get("materials",{}), "server")
        latency=(time.monotonic()-begun)*1000
        server_bytes=working_set(active)
        def join(name,simulated=False,suffix=""):
            api, client_env=launch_api()
            client_env.update(DJEHUTI_GAMEPLAY_SECRET=keys[name],DJEHUTI_DEV_VR_FIXTURE="1")
            report=root / f"{name}{suffix}.json"
            command=["--data-dir",root / f"user-{name}","--join","127.0.0.1","--world","lab",
                     "--gameplay-port",port,"--player",name,"--client-output",report]
            if simulated:
                command.append("--vr-sim")
            process=start(player,command,root,client_env)
            resources.callback(stop,process)
            state=poll(lambda: app_ready(report,"active"),duration=55,process=process)
            return api,report,process,state["entity"]
        vr, alice, alice_process, left=join("alice",True)
        desktop_api, bob, bob_process, right=join("bob")
        assert left!=right,(left,right)
        poll(lambda: load(bob).get("installedMaterials",{}).get("materials",0)>0,process=bob_process)
        material_ok(load(bob)["installedMaterials"], "joined client")
        poll(lambda: load(alice).get("vr",{}).get("frames",0)>1,process=alice_process)
        assert load(bob).get("vr",{}).get("presentation")=="desktop"
        def ui_ready():
            report=load(bob).get("gameUi",{})
            return report if report.get("callbacks",0)>0 else None
        ui=poll(ui_ready,process=bob_process)
        width,height=ui["viewportWidth"],ui["viewportHeight"]
        scale=min(width/800,height/450)
        position={"action":"click","x":(width-800*scale)/2+151*scale,"y":(height-450*scale)/2+224*scale}
        assert result(desktop_api,"ui.input",position)["handled"]
        rejected=poll(lambda: (data if (data:=load(bob)).get("resultSeq",0)>0 else None),process=bob_process)
        assert not rejected["resultOk"],rejected
        sent=result(vr,"vr.input",{"action":"sample","left":[0,1.5,0,0,0,0,1],"leftY":.4})
        assert sent["handled"]
        before=pose(load(bob),left)
        poll(lambda: pose(load(bob),left) and abs(pose(load(bob),left)[2]-before[2])>.12,process=bob_process)
        result(vr,"vr.input",{"action":"sample"})
        stop(bob_process)
        poll(lambda: len(ready()["clients"])==1,process=active,duration=30)
        assert join("bob",suffix="-rejoin")[3]==right
        stop(alice_process)
        stop_path.touch()
        assert active.wait(timeout=30)==0
    stop_path.unlink()
    restart = ["--data-dir", root / "server-data", "--world", "lab", "--ticks", 4]
    command(server, restart, root, os.environ, 0)
    marker = root / "server-data" / "worlds" / "server" / "lab.game.json"
    incompatible = load(marker)
    incompatible["content"] = "incompatible"
    marker.write_text(json.dumps(incompatible), encoding="utf-8")
    rejection = command(server, restart, root, os.environ, 2)
    assert "different game or content version" in rejection.stderr, rejection
    return {"serverStartupMs":round(latency,1),"serverWorkingSetBytes":server_bytes}


def release_smoke(player,server,root):
    data=root/"release-user"
    logfile=data/"logs"/"game.log"
    env=dict(os.environ,DJEHUTI_DEV_ENABLE="1",DJEHUTI_DEV_PORT=str(unused_port()))
    started=time.monotonic()
    process=start(player,["--play","--data-dir",data],root,env)
    try:
        poll(lambda: logfile.exists() and "World ready" in logfile.read_text(encoding="utf-8"),
             duration=45,process=process)
        player_ms=(time.monotonic()-started)*1000
        memory=working_set(process)
    finally:
        stop(process)
    started=time.monotonic()
    command(server,["--ticks",8,"--data-dir",root/"release-server"],root,env,0)
    return {"startupMs":round(player_ms,1),"playerWorkingSetBytes":memory,
            "serverEightTicksMs":round((time.monotonic()-started)*1000,1)}


def main(editor,templates,work,release=False):
    with tempfile.TemporaryDirectory(dir=work,prefix="standalone-") as folder:
        root=Path(folder)
        stage=root / "fresh-export"
        info=root / "export.json"
        env=dict(os.environ,DJEHUTI_DEV_EXPORT_FIXTURE="1")
        profile="release-combined" if release else "verify-combined"
        print("Exporting and validating the authored deployment lab",flush=True)
        command(editor,["--verify-standalone-export","--isolated-fixture","--output",stage,"--templates",templates,
                        "--profile",profile,"--result",info],root,env,0)
        exported=load(info)
        assert exported["ok"] and exported["resourceBytes"]>0,exported
        rejected_output=root / "rejected-export"
        fixture=["--verify-standalone-export","--isolated-fixture","--output",rejected_output,
                 "--profile",profile,"--result",info]
        command(editor,[*fixture,"--templates",root/"absent-templates"],root,env,2)
        assert "missing" in load(info)["error"].lower(),load(info)
        command(editor,[*fixture,"--templates",templates,"--version","incompatible/version"],root,env,2)
        assert not rejected_output.exists()
        command(editor,["--verify-standalone-export","--isolated-fixture","--output",stage,"--templates",templates,
                        "--result",info],root,env,2)
        assert not load(info)["ok"]
        print("Moving the distribution and checking corruption handling",flush=True)
        moved=root / "independent installation"
        shutil.move(str(stage),str(moved))
        client=moved / "client"
        player=client / "DjehutiGamePlayer.exe"
        server=moved / "server" / "CreationEngineServer.exe"
        assert player.is_file() and server.is_file() and (moved/"distribution.zip").is_file()
        manifest=load(client/"game-package.json")
        assert manifest["contentId"]==load(moved/"server"/"game-package.json")["contentId"]
        archive=client/"game-content.zip"
        with ZipFile(archive) as resources:
            for name in resources.namelist():
                if name.endswith(".character.json"):
                    source = json.loads(resources.read(name)).get("source", "")
                    assert not PureWindowsPath(source).is_absolute(), name
        hidden=archive.with_suffix(".missing")
        archive.rename(hidden)
        command(player,["--validate-package","--result",info],root,os.environ,2)
        assert "missing" in load(info)["error"].lower()
        hidden.rename(archive)
        with archive.open("ab") as stream:
            stream.write(b"corruption-test")
        command(player,["--validate-package","--result",info],root,os.environ,2)
        assert "corrupt" in load(info)["error"].lower()
        shutil.copyfile(moved/"server"/archive.name,archive)
        command(player,["--validate-package","--result",info],root,os.environ,0)
        before=snapshot(moved)
        for file in moved.rglob("*"):
            if file.is_file():
                file.chmod(stat.S_IREAD)
        try:
            print("Running the transferred executables against separate writable data",flush=True)
            if release:
                metrics=release_smoke(player,server,root)
            else:
                metrics=local(player,root)
                metrics.update(multiplayer(player,server,root))
            assert before==snapshot(moved),"The runtime modified installation content."
        finally:
            for file in moved.rglob("*"):
                if file.is_file():
                    file.chmod(stat.S_IREAD|stat.S_IWRITE)
        metrics.update({key:exported[key] for key in ("elapsedMs","packageBytes","resourceBytes","runtimeBytes","archiveBytes")})
        print("Standalone deployment measurements",json.dumps(metrics),flush=True)


if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("--editor",type=Path,required=True)
    p.add_argument("--templates",type=Path,required=True)
    p.add_argument("--work",type=Path,required=True)
    p.add_argument("--release",action="store_true")
    args=p.parse_args()
    args.work.mkdir(parents=True,exist_ok=True)
    main(args.editor.resolve(),args.templates.resolve(),args.work.resolve(),args.release)
