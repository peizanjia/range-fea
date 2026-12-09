"""Generate the native antenna model and the N5 ring-down project from the archive.

Build the generate-coursework-antenna-rbm target and pass its executable.
"""

import argparse
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import numpy as np


REPO = Path(__file__).resolve().parents[2]
EXAMPLE = REPO / "src/fea/examples/antenna-control"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generator", type=Path, required=True)
    parser.add_argument("--archive", type=Path, default=EXAMPLE / "antenna.npz")
    parser.add_argument("--output", type=Path, default=EXAMPLE / "antenna.rbm")
    parser.add_argument("--settings", type=Path, default=EXAMPLE / "n5-ringdown.json")
    parser.add_argument("--project-output", type=Path, default=EXAMPLE / "antenna-ringdown.rcontrol")
    args = parser.parse_args()
    output = args.output.resolve()
    if not output.is_relative_to(REPO) or output.suffix != ".rbm":
        parser.error("Output must be a native .rbm file in this checkout")
    project_output = args.project_output.resolve()
    if not project_output.is_relative_to(REPO) or project_output.suffix != ".rcontrol":
        parser.error("Project output must be a .rcontrol file in this checkout")

    artifacts = REPO / "artifacts"
    artifacts.mkdir(exist_ok=True)
    with TemporaryDirectory(prefix="antenna-rbm-", dir=artifacts) as temporary, np.load(args.archive) as source:
        target = Path(temporary)
        inputs = target / "inputs.json"
        snapshot = target / "roundtrip.json"
        native = target / "antenna.rbm"
        project = target / "antenna-ringdown.rcontrol"
        inputs.write_text(
            json.dumps({key: source[key].tolist() for key in source.files}, allow_nan=False), encoding="utf-8"
        )
        subprocess.run(
            [str(args.generator.resolve()), str(inputs), str(native), str(snapshot),
             str(args.settings.resolve()), str(project)],
            check=True,
        )
        reloaded = json.loads(snapshot.read_text(encoding="utf-8"))
        for key, values in reloaded.items():
            if key == "schema":
                continue
            np.testing.assert_array_equal(values, source[key], err_msg=key)
        native.replace(output)
        project.replace(project_output)


if __name__ == "__main__":
    main()
