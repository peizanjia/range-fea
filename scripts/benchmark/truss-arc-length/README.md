# Static continuation through two-bar truss limit points

The native benchmark traces the equilibrium of two elastic TRUSS1 members through two load folds. The apex translates in both planar directions and the anchor coordinates are fixed. Range assembles the internal force and consistent tangent using current chord geometry and the elastic axial laws. An external predictor–corrector solves the two free force equations and a continuation constraint for the two apex translations and the downward load.

The initial tangent points toward increasing load. At each accepted state the preceding unit tangent orients the next one. The corrector enforces the hyperplane normal to that tangent through the predicted point. The load tangent can change sign while the displacement tangent stays forward along the same branch. This benchmark follows simple limit points. Branch switching at a bifurcation, dynamic snap-through, and general continuum or material nonlinearities are outside its scope.

The symmetric fixture has a closed-form first limit load. The unequal fixture uses a right member with 65% of the left member’s axial rigidity and develops horizontal motion. Its reference is an independent scalar bisection of horizontal force equilibrium at prescribed downward displacement, followed by a one-dimensional maximum search. Both fixtures check the full trace against independent chord forces, check the unit-tangent direction and load turns, and compare two continuation steps.

## Run

Use an existing Linux build with the Range solver, model and base static libraries, compatible Qt 6 development libraries, a C++20 compiler and Python 3.11 or newer. Choose fresh output locations inside the checkout.

```bash
python3 -I -B scripts/benchmark/truss-arc-length/run-native.py \
  --libraries build/linux-review \
  --build build/truss-arc-length-coursework \
  --output artifacts/truss-arc-length-coursework
```

The runner saves four accepted-point CSVs, verification metrics, and the SHA-256 digests of its source, linked archives and executable. The original `benchmark.py` provides a separate one-coordinate analytical example.

The native solver-library implementation uses `RStructuralTrussArcLength`. Build and run `tst_structural_truss_arc_length` to repeat the two-bar cases with native model inputs, force a failed corrector, reopen accepted checkpoints, and read back a committed MODEL. The benchmark above provides the independent comparison. [Solver-library acceptance](../../../docs/rounds/2026-12-01-long-cycle-roadmap/EXECUTION_QUEUE.md#m21-弧长装配复算)
