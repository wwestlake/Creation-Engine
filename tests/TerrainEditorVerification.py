"""Drive the running editor's terrain tool through its real viewport and check what it does (Source/Terrain/TerrainVerification.h):
generate terrain, step through every debug view capturing the viewport, sculpt through the pointer path, and compare the results with
independent counts of the world, the field and the physics world."""

import argparse
import json
import os
from pathlib import Path
import shutil

from StandaloneDistribution import command


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    output = (args.work / "terrain-editor-verification").resolve()
    shutil.rmtree(output, ignore_errors=True)
    env = dict(os.environ, DJEHUTI_DEV_TERRAIN_FIXTURE="1")
    command(args.editor.resolve(), ["--verify-terrain", output], args.work.resolve(), env, 0)
    report = json.loads((output / "report.json").read_text(encoding="utf-8"))
    failed = [check for check in report["checks"] if not check["ok"]]
    assert report["ok"] and not failed, failed
    assert len(report["checks"]) >= 25, len(report["checks"])
    assert len(report["captures"]) >= 10 and all((output / name).stat().st_size > 1000 for name in report["captures"]), report["captures"]
    print(f"terrain tool verified in the running editor: {len(report['checks'])} checks, {len(report['captures'])} viewport captures in {output}")


if __name__ == "__main__":
    main()
