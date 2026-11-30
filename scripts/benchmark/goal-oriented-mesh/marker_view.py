#!/usr/bin/env python3
"""Export the two verified base-mesh marking sets for a coursework viewer."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def export(verification, output):
    report = json.loads(verification.read_text())
    if not report.get("overall_passed") or not report.get("distinct_target_marking_passed"):
        raise ValueError("A completed verified two-goal study is required")
    rows = [report["trajectories"][key][0] for key in ("goal_left", "goal_right")]
    records = []
    for row in rows:
        path = (verification.parent / row["data_file"]).resolve()
        if not path.is_relative_to(verification.parent.resolve()) or digest(path) != row["data_sha256"]:
            raise ValueError("Mesh payload path or identity mismatch")
        with np.load(path, allow_pickle=False) as payload:
            records.append({key: payload[key].copy() for key in
                            ("nodes", "cells", "marked_cells", "signed_local_contributions", "displacement")})
    np.testing.assert_array_equal(records[0]["nodes"], records[1]["nodes"])
    np.testing.assert_array_equal(records[0]["cells"], records[1]["cells"])
    result = {"schema_version": 1, "nodes": records[0]["nodes"].tolist(),
              "cells": records[0]["cells"].tolist(),
              "goal_left": records[0]["marked_cells"].tolist(),
              "goal_right": records[1]["marked_cells"].tolist(),
              "goal_left_signed_contributions": records[0]["signed_local_contributions"][:, 0].tolist(),
              "goal_right_signed_contributions": records[1]["signed_local_contributions"][:, 1].tolist(),
              "displacement_m": records[0]["displacement"].tolist(),
              "units": {"position": "m", "displacement": "m", "signed_contribution": "m"},
              "verification_file": verification.name, "verification_sha256": digest(verification),
              "exporter_sha256": digest(Path(__file__).resolve()),
              "source_data_sha256": [row["data_sha256"] for row in rows],
              "physics_sha256": report["physics_sha256"]}
    output.write_text(json.dumps(result, separators=(",", ":"), allow_nan=False) + "\n")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("verification", type=Path)
    args = parser.parse_args()
    output = args.verification.parent / "mesh-marker-view.json"
    export(args.verification, output)
    print(output)


if __name__ == "__main__":
    main()
