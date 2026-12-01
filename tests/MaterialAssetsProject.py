"""Material graph persistence against a real project: save, refuse unresolvable graphs, close, reopen and load."""

import argparse
import os
from pathlib import Path
import tempfile

from GameplayIntegration import load
from StandaloneDistribution import command


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.work, ignore_cleanup_errors=True) as directory:
        root = Path(directory).resolve()
        result = root / "material-assets.json"
        env = dict(os.environ, DJEHUTI_DEV_EXPORT_FIXTURE="1")
        command(args.editor.resolve(), ["--verify-material-assets", "--result", result], args.work.resolve(), env, 0)
        data = load(result)
        assert data["ok"] and data["materials"] == 1 and data["textures"] == 2 and data["refusedFilePath"], data
    print("material graph assets persist through a project close and reopen")


if __name__ == "__main__":
    main()
