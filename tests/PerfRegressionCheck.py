"""Self-test of scripts/perf_regression.py: baselines pass, a regression in each metric class fails, unmeasured metrics are SKIPPED."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "scripts"))
import perf_regression as p

BASE = {"world_ready_s": 11.4, "warm_startup_s": 10.0, "reception_open_s": 0.72, "warehouse_open_s": 1.0, "scene_save_call_s": 0.05,
        "mesh_creations": 247, "mesh_creations_library_load": 191, "shadow_pass_max_gpu_ms": 0.99, "warm_shader_compiles": 0, "scene_save_shader_compiles": 0}
failures = 0
def expect(cond, what):
    global failures
    if not cond: print("FAIL:", what); failures += 1

rows, breaches = p.check(BASE, "Release")
expect(not breaches, "baseline values pass on Release")
for name, bad in (("world_ready_s", 20.0), ("warehouse_open_s", 3.0), ("mesh_creations", 300), ("mesh_creations_library_load", 220), ("warm_shader_compiles", 1),
                  ("scene_save_shader_compiles", 1), ("shadow_pass_max_gpu_ms", 5.0), ("scene_save_call_s", 0.5)):
    m = dict(BASE); m[name] = bad
    expect(any(name in b for b in p.check(m, "Release")[1]), name + " regression is detected")
m = dict(BASE); m["warehouse_open_s"] = 4.8
expect(not p.check(m, "Release", hardware=1.0)[1] == [] , "4.8 s warehouse open fails on Release")
expect(p.check(m, "Debug")[1] == [], "4.8 s warehouse open is within the Debug limit")
m = dict(BASE); m["warm_shader_compiles"] = 1
expect(p.check(m, "Debug", hardware=3.0)[1] != [], "compile counts never scale with hardware")
partial = {"mesh_creations": 247}
expect(any(r[3] == "SKIPPED" for r in p.check(partial, "Release")[0]), "unmeasured metrics are reported SKIPPED")
expect(p.check(partial, "Release", require_all=True)[1] != [], "--require-all fails on unmeasured metrics")
import tempfile, json
with tempfile.TemporaryDirectory() as d:
    with open(os.path.join(d, "render_diag.jsonl"), "w") as f:
        for g, m in ((45, 0), (45, 175), (90, 191), (90, 217), (90, 247)):
            f.write(json.dumps({"cat": "shader-cache", "graphCompiles": g, "meshUploads": m, "compiles": 0}) + "\n")
    expect(p.library_load_mesh_uploads(d) == 191, "library-load mesh uploads are read at the first event with the final graph count")
print("Performance regression check passed." if not failures else "Performance regression check FAILED.")
sys.exit(1 if failures else 0)
