"""Regression thresholds for an editor run captured with DJEHUTI_RENDER_DIAG (CE order 2026-12-21, section 8).

Usage: python scripts/acceptance_thresholds.py <diag-dir> --config Debug|Release [--after-frame N] [--until-frame M] [--engine-log <engine.log>] [--entities N]

Checks a render_diag.jsonl for a run that sat idle in a loaded scene after frame N (default 0):
  * idle CPU frame time (sum of a frame's sampled laps) and GPU frame time percentiles against per-configuration limits
  * shadow GPU time, warm-start shader compiles, scene-save shader recompiles (from `shader-link` events after the idle point)
  * no GL error lines in engine.log
Exit status 1 and one line per breach when a threshold is exceeded. The limits are deliberately above what a healthy machine
measures (Release idle warehouse 2026-12-21: CPU p99 15.5 ms, GPU p99 9.5 ms) so noise does not fail the check, and well below the
spikes this order removed (CPU frames of 100-300 ms, GPU frames of 100+ ms).
"""
import argparse, collections, json, sys

LIMITS = {
    "Release": {"cpu_p99": 30.0, "cpu_max": 120.0, "gpu_p99": 20.0, "gpu_max": 60.0, "shadow_gpu_p95": 0.99 * 3},
    "Debug":   {"cpu_p99": 80.0, "cpu_max": 400.0, "gpu_p99": 30.0, "gpu_max": 100.0, "shadow_gpu_p95": 0.99 * 3},
}


def pct(values, p):
    values = sorted(values)
    return values[min(len(values) - 1, int(len(values) * p))] if values else 0.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("diag")
    ap.add_argument("--config", choices=sorted(LIMITS), required=True)
    ap.add_argument("--after-frame", type=int, default=0)
    ap.add_argument("--until-frame", type=int, default=1 << 60, help="end of the idle window (scene loads and client windows are not idle)")
    ap.add_argument("--engine-log")
    args = ap.parse_args()
    cpu, gpu = collections.defaultdict(float), collections.defaultdict(float)
    shadow = []
    links_after = 0
    with open(args.diag.rstrip("/\\") + "/render_diag.jsonl", encoding="utf-8", errors="replace") as handle:
        for line in handle:
            try: e = json.loads(line)
            except ValueError: continue
            cat = e.get("cat")
            if cat == "lap" and args.after_frame < e.get("frame", 0) <= args.until_frame: cpu[e["frame"]] += e["cpuMs"]
            elif cat == "gpu" and args.after_frame < e.get("frame", 0) <= args.until_frame:
                gpu[e["frame"]] += e["gpuMs"]
                if e.get("name") == "shadows": shadow.append(e["gpuMs"])
            elif cat == "shader-link" and args.after_frame < e.get("frame", 0) <= args.until_frame: links_after += 1
    limits = LIMITS[args.config]
    cv, gv = list(cpu.values()), list(gpu.values())
    report = {"cpu_p50": pct(cv, .5), "cpu_p99": pct(cv, .99), "cpu_max": max(cv or [0]), "gpu_p50": pct(gv, .5), "gpu_p99": pct(gv, .99),
              "gpu_max": max(gv or [0]), "shadow_gpu_p95": pct(shadow, .95), "frames": len(cv)}
    breaches = ["%s %.2f > %.2f" % (k, report[k], limit) for k, limit in limits.items() if report[k] > limit]
    if report["frames"] < 100: breaches.append("only %d sampled frames after frame %d; capture a longer idle window" % (report["frames"], args.after_frame))
    if links_after: breaches.append("%d shader link(s) after the idle point (warm start and scene saves must compile nothing)" % links_after)
    if args.engine_log:
        errors = sum(1 for l in open(args.engine_log, encoding="utf-8", errors="replace") if "[gl] error" in l)
        report["gl_errors"] = errors
        if errors: breaches.append("%d GL error line(s) in the engine log" % errors)
    print(json.dumps({k: (round(v, 2) if isinstance(v, float) else v) for k, v in report.items()}))
    for b in breaches: print("BREACH:", b)
    return 1 if breaches else 0


if __name__ == "__main__":
    sys.exit(main())
