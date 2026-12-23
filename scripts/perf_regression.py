"""Automated performance regression check against the acceptance baselines (CE order 2026-12-22, section 4).

  python scripts/perf_regression.py capture --out <measurements.json> --config Release --reception <sceneId> --warehouse <sceneId> [--diag-dir D] [--engine-log L] [--client-log C]
      Drives a running editor through the Developer API (DJEHUTI_DEV_URL, DJEHUTI_DEV_TOKEN) and times scene.open for both scenes and the
      scene.save {background:true} call; then reads render_diag.jsonl, engine.log and the exported client log for the other metrics.
  python scripts/perf_regression.py check <measurements.json> [--hardware-scale N]
      Compares a measurements file with scripts/perf_baselines.json. Exit 1 and one BREACH line per regression; unmeasured metrics are
      reported as SKIPPED (never silently passed) and fail with --require-all.

The measurement boundaries are fixed in perf_baselines.json so a number always means the same thing.
"""
import argparse, json, os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))


def load_baselines():
    with open(os.path.join(HERE, "perf_baselines.json"), encoding="utf-8") as handle:
        return json.load(handle)


def limit(spec, scales, config, hardware):
    scale = scales[config][spec["scale"]]
    if spec["scale"] != "none":
        scale *= hardware
    return (spec["baseline"] * spec["factor"] + spec["slack"]) * scale


def check(measured, config, hardware=1.0, require_all=False):
    base = load_baselines()
    rows, breaches = [], []
    for name, spec in base["metrics"].items():
        value = measured.get(name)
        if value is None:
            rows.append((name, None, None, "SKIPPED"))
            if require_all: breaches.append("%s was not measured" % name)
            continue
        bound = limit(spec, base["scales"], config, hardware)
        ok = value <= bound
        rows.append((name, value, bound, "ok" if ok else "BREACH"))
        if not ok:
            breaches.append("%s %.3f > %.3f (baseline %s, %s)" % (name, value, bound, spec["baseline"], spec["boundary"]))
    return rows, breaches


def read_diag(diag_dir, open_start_ms=None):
    path = os.path.join(diag_dir.rstrip("/\\"), "render_diag.jsonl")
    shadows, caches, meshes, last_t = [], [], 0, 0
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            try: e = json.loads(line)
            except ValueError: continue
            cat, t = e.get("cat"), e.get("t", 0)
            last_t = max(last_t, t)
            if cat == "gpu" and e.get("name") == "shadows": shadows.append((t, e["gpuMs"]))
            elif cat == "shader-cache": caches.append((t, e.get("compiles", 0), e.get("meshUploads", 0)))
            elif cat == "mesh-upload" and (open_start_ms is None or t >= open_start_ms): meshes += 1
    return shadows, caches, meshes, last_t


def library_load_mesh_uploads(diag_dir):
    """Mesh uploads at the moment the last material graph of the library finished loading (the first shader-cache event that carries the
    final graphCompiles value). The 191 baseline of 2026-12-20/22 was measured at this point; the world scene then adds more meshes."""
    path = os.path.join(diag_dir.rstrip("/\\"), "render_diag.jsonl")
    events = []
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            try: e = json.loads(line)
            except ValueError: continue
            if e.get("cat") == "shader-cache" and "graphCompiles" in e: events.append((e["graphCompiles"], e.get("meshUploads", 0)))
    if not events: return None
    final = max(g for g, m in events)
    return next(m for g, m in events if g == final)


def capture(args):
    sys.path.insert(0, HERE)
    from developer_api import Client
    client = Client.from_environment()
    measured = {}

    def timed(command, arguments, wait=60.0):
        start = time.perf_counter()
        job = client.run(command, arguments, wait=wait)
        if job["state"] != "succeeded": raise SystemExit("%s failed: %s" % (command, json.dumps(job)[:300]))
        return time.perf_counter() - start

    for key, scene in (("reception_open_s", args.reception), ("warehouse_open_s", args.warehouse)):
        if scene:
            timed("scene.open", {"sceneId": scene})  # first open warms the OS cache and is not the measurement
            measured[key] = timed("scene.open", {"sceneId": scene})
    save_t = 0.0
    if args.diag_dir:
        save_t = read_diag(args.diag_dir)[3]  # diag time of the last event before the save
    measured["scene_save_call_s"] = timed("scene.save", {"background": True}, wait=10.0)
    time.sleep(args.settle)
    if args.diag_dir:
        shadows, caches, meshes, last_t = read_diag(args.diag_dir)
        idle_from = last_t - args.settle * 1000
        measured["shadow_pass_max_gpu_ms"] = max([g for t, g in shadows if t >= idle_from] or [0.0])
        # A shader-link event is also written for a binary-cache load, so compilations come from the composer's own counter.
        if caches:
            measured["warm_shader_compiles"] = caches[-1][1]
            before = [c for t, c, m in caches if t <= save_t]
            after = [c for t, c, m in caches if t > save_t]
            if before and after: measured["scene_save_shader_compiles"] = max(after) - before[-1]
        measured["editor_mesh_uploads"] = meshes
    if args.client_diag_dir:
        _, caches, _, _ = read_diag(args.client_diag_dir)
        if caches: measured["mesh_creations"] = max(m for t, c, m in caches)
        library = library_load_mesh_uploads(args.client_diag_dir)
        if library is not None: measured["mesh_creations_library_load"] = library
    if args.engine_log:
        text = open(args.engine_log, encoding="utf-8", errors="replace").read()
        ready = re.findall(r"\[startup\] ready .*?(\d+(?:\.\d+)?) ?s", text)
        if ready: measured["warm_startup_s"] = float(ready[-1])
        elif args.engine_start:
            # The log carries wall-clock stamps: process start (--engine-start HH:MM:SS.mmm) to the "100% ... is ready" line.
            stamp = re.findall(r"(\d\d):(\d\d):(\d\d)[.,](\d+)[^\n]*\[startup\] 100% [^\n]*is ready", text)
            if stamp:
                h, m, sec, ms = stamp[-1]
                end = int(h) * 3600 + int(m) * 60 + int(sec) + int(ms) / (10.0 ** len(ms))
                h, m, rest = args.engine_start.split(":"); start = int(h) * 3600 + int(m) * 60 + float(rest)
                measured["warm_startup_s"] = end - start
    if args.client_log:
        text = open(args.client_log, encoding="utf-8", errors="replace").read()
        ready = re.findall(r"World ready in ([0-9.]+) ms", text)
        if ready: measured["world_ready_s"] = float(ready[-1]) / 1000.0
    json.dump({"config": args.config, "metrics": measured}, open(args.out, "w"), indent=2)
    print(json.dumps(measured))
    return 0


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="action")
    c = sub.add_parser("capture")
    c.add_argument("--out", required=True); c.add_argument("--config", choices=("Debug", "Release"), required=True)
    c.add_argument("--reception"); c.add_argument("--warehouse"); c.add_argument("--diag-dir"); c.add_argument("--engine-log"); c.add_argument("--client-log"); c.add_argument("--client-diag-dir"); c.add_argument("--engine-start")
    c.add_argument("--settle", type=float, default=5.0)
    k = sub.add_parser("check")
    k.add_argument("measurements"); k.add_argument("--hardware-scale", type=float, default=1.0); k.add_argument("--require-all", action="store_true")
    args = ap.parse_args()
    if not args.action: ap.error("an action (capture or check) is required")
    if args.action == "capture": return capture(args)
    data = json.load(open(args.measurements, encoding="utf-8"))
    rows, breaches = check(data["metrics"], data["config"], args.hardware_scale, args.require_all)
    for name, value, bound, status in rows:
        print("%-28s %-8s %s" % (name, status, "" if value is None else "measured %.3f limit %.3f" % (value, bound)))
    for b in breaches: print("BREACH:", b)
    return 1 if breaches else 0


if __name__ == "__main__":
    sys.exit(main())
