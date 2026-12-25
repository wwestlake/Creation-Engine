"""Streamed navigation on the headless Server (docs/NAVIGATION.md "Streamed tiles"): a centre sweeps over a 400 m floor with a
resident cap of 12 tiles; checks tiles are built and evicted, never exceed the cap, paths exist inside the resident area,
invalidation drops tiles, and that process memory is bounded (a short and a long sweep peak within --growth-kb)."""
import argparse, json, os, shutil, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXTURE = HERE / "NavStreamFixture"
FLAGS = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000) if os.name == "nt" else 0


def run(server, work, ticks):
    store = work / f"store-{ticks}"
    shutil.rmtree(store, ignore_errors=True)
    out = work / f"state-{ticks}.json"
    out.unlink(missing_ok=True) if hasattr(out, "unlink") and sys.version_info >= (3, 8) else (out.exists() and out.unlink())
    args = [str(server), "--unattended", "--world", "nav-stream", "--provider", "memory", "--store", str(store), "--gameplay-fixture", str(FIXTURE),
            "--local", "--ticks", str(ticks), "--client-output", str(out)]
    process = subprocess.Popen(args, cwd=server.parent, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, creationflags=FLAGS)
    peak = 0
    start = time.time()
    while process.poll() is None and time.time() - start < 240:
        probe = subprocess.run(["powershell", "-NoProfile", "-Command", "(Get-Process -Id %d -ErrorAction SilentlyContinue).WorkingSet64" % process.pid],
                               stdout=subprocess.PIPE, universal_newlines=True, creationflags=FLAGS).stdout.strip()
        if probe.isdigit():
            peak = max(peak, int(probe) // 1024)
        time.sleep(0.3)
    if process.poll() is None:
        process.kill()
        return None, peak, -1
    state = json.loads(out.read_text(encoding="utf-8-sig")) if out.exists() else None
    return state, peak, process.returncode


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", required=True)
    parser.add_argument("--work", required=True)
    parser.add_argument("--short", type=int, default=400)
    parser.add_argument("--long", type=int, default=3000)
    parser.add_argument("--growth-kb", type=int, default=32768)
    a = parser.parse_args()
    work = Path(a.work) / "nav-stream"
    work.mkdir(parents=True, exist_ok=True)
    server = Path(a.server)
    _, peak_short, rc0 = run(server, work, a.short)
    state, peak_long, rc = run(server, work, a.long)
    app = (state or {}).get("application") or {}
    bad = []

    def check(name, ok, info=""):
        print(f"[{'PASS' if ok else 'FAIL'}] {name} {info}")
        if not ok:
            bad.append(name)

    check("server ran", rc == 0 and state is not None, f"rc={rc}")
    check("configured", app.get("n_config") == 1)
    check("tiles built beyond the cap (eviction happened)", (app.get("n_built_total") or 0) > 12, f"built={app.get('n_built_total')}")
    check("resident tiles never exceed the cap", 0 < (app.get("n_peak_pub") or 0) <= 12, f"peak={app.get('n_peak_pub')}")
    check("no stream failures", app.get("n_fail_pub") == 0, f"failures={app.get('n_fail_pub')}")
    check("paths found inside the resident area", (app.get("n_paths_pub") or 0) >= 10, f"paths={app.get('n_paths_pub')}")
    check("invalidate dropped tiles", (app.get("n_invalidated") or 0) > 0, f"dropped={app.get('n_invalidated')}")
    growth = peak_long - peak_short
    check("bounded memory", rc == 0 and rc0 == 0 and growth < a.growth_kb, f"{a.short} ticks peak {peak_short} KB, {a.long} ticks peak {peak_long} KB, growth {growth} KB (limit {a.growth_kb})")
    sys.exit(1 if bad else 0)


main()
