# Native plane-strain cross-check

The manufactured TRI3 problem from the [standalone benchmark](README.md) also runs through the Range FEA static solver. The cross-check compares the primal displacement and two adjoint fields independently on six meshes. It starts with the same unit-square mesh for both goals. Local indicators from the native primal and adjoints generate one conforming refinement for each goal. Each accepted mesh has its own nested enrichment for the dual-weighted residual check.

The experiment integrates the manufactured body force and the two weighted displacement goals using the benchmark's element quadrature. It stores the resulting equivalent nodal loads in native RBM files using zero-volume point groups. This gives the independent and native experiments the same discrete right-hand sides. The native solver assembles its own elastic stiffness and solves all three right-hand sides as separate static jobs. The cross-check then evaluates its results against the independent TRI3 stiffness and solves. The goal functionals and refinement remain in the Python driver.

## Run

Use a compatible Linux Unix Makefiles build with the native solver and static model, base and TetGen libraries. The writer builds with the installed Qt 6 Core and Gui development packages, `pkg-config` and a C++20 compiler with OpenMP. Use a Python environment with NumPy and SciPy.

```bash
python3 -I -B scripts/benchmark/goal-oriented-mesh/native_check.py \
  --libraries build/linux-review \
  --output artifacts/goal-oriented-mesh-native/run-01
```

Use a fresh output directory for each run. The writer goes to `build/goal-oriented-mesh-native/` by default. The output contains the preserved input RBMs, accepted native results, displacement tables, solver logs and `verification.json`. The driver checks exact node coordinate agreement, zero constrained translations, each free residual, weighted goal agreement, the global enriched DWR identity and distinct marking neighborhoods. The result hashes cover the input model, native result payload and extracted fields.

This is a small-strain isotropic linear-elastic verification. The benchmark does not exercise native body-force quadrature, the GUI, general material interfaces or geometric nonlinear continuum elements.
