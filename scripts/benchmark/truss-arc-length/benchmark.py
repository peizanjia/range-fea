#!/usr/bin/env python3
"""Trace the quasi-static equilibrium of a shallow elastic two-bar truss."""
import argparse
import csv
import json
import math
from pathlib import Path

import numpy as np


def restoring_force(displacement, half_span, rise, axial_rigidity):
    """Vertical restoring force and derivative for the current two-bar geometry."""
    reference = math.hypot(half_span, rise)
    height = rise - displacement
    length = math.hypot(half_span, height)
    force = 2*axial_rigidity * (1/length - 1/reference) * height
    slope = 2*axial_rigidity * (1/reference - half_span**2/length**3)
    return force, slope


def trace(half_span, rise, axial_rigidity, arc_step):
    """Predict on the unit tangent and correct on the perpendicular hyperplane."""
    if not all(math.isfinite(value) and value > 0
               for value in (half_span, rise, axial_rigidity, arc_step)):
        raise ValueError("Truss dimensions, axial rigidity and arc step must be positive")
    # Scale displacement by rise and force by the characteristic shallow-truss force.
    force_scale = axial_rigidity*(rise/half_span)**3
    states = [np.zeros(2)]
    for _ in range(math.ceil(7/arc_step)):
        previous = states[-1]
        _, slope = restoring_force(rise*previous[0], half_span, rise, axial_rigidity)
        tangent = np.array([1., slope*rise/force_scale])
        tangent /= np.linalg.norm(tangent)
        predicted = previous + arc_step*tangent
        candidate = predicted.copy()
        for _ in range(12):
            force, slope = restoring_force(rise*candidate[0], half_span, rise, axial_rigidity)
            residual = np.array([force/force_scale-candidate[1], tangent @ (candidate-predicted)])
            if np.linalg.norm(residual, ord=np.inf) <= 1e-12:
                break
            jacobian = np.vstack((np.array([slope*rise/force_scale, -1.]), tangent))
            candidate += np.linalg.solve(jacobian, -residual)
        else:
            raise RuntimeError("Arc-length continuation corrector did not converge")
        states.append(candidate)
        if candidate[0] >= 2:
            return np.array(states)*[rise, force_scale]
    raise RuntimeError("Arc-length continuation exhausted its step budget")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trace", type=Path, required=True)
    args = parser.parse_args()
    span, rise, rigidity = 1., .15, 1e5
    states = trace(span, rise, rigidity, .02)
    refined = trace(span, rise, rigidity, .01)
    equilibrium = np.array([restoring_force(q, span, rise, rigidity) for q, _ in states])
    reference_length = math.hypot(span, rise)
    limit_length = (reference_length*span**2)**(1/3)
    limit_displacement = rise-math.sqrt(limit_length**2-span**2)
    limit_force, _ = restoring_force(limit_displacement, span, rise, rigidity)
    errors = [float(abs(path[:,1].max()-limit_force)/limit_force) for path in (states, refined)]
    max_residual = float(np.max(np.abs(equilibrium[:,0]-states[:,1])))
    if (max_residual > 1e-8 or max(errors) > 2e-3 or errors[1] > errors[0]
            or not (np.any(equilibrium[:,1] < 0) and states[:,0].max() >= 2*rise)):
        raise RuntimeError("The computed path did not reproduce the analytical limit point and post-limit branch")
    with args.trace.open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["downward_displacement_m", "vertical_force_n", "tangent_n_per_m"])
        writer.writerows(np.column_stack((states, equilibrium[:,1])))
    print(json.dumps({
        "scope": "symmetric axial elastic bars with current chord geometry and fixed horizontal apex displacement",
        "analytical_limit_force_n": limit_force,
        "analytical_limit_displacement_m": limit_displacement,
        "relative_sampled_peak_error": errors,
        "maximum_equilibrium_residual_n": max_residual,
        "steps": int(len(states)-1),
    }, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
