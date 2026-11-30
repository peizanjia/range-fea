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

## Bounded two-goal and cost study

`native_study.py` extends the cross-check to independent uniform, left-goal and
right-goal histories, starting from the same 8×8 mesh. It preserves the original
`native_check.py` entry point. Run in a Python environment with NumPy and SciPy:

```bash
OPENBLAS_NUM_THREADS=1 python3 -I -B scripts/benchmark/goal-oriented-mesh/native_study.py \
  --libraries build/coursework-gui --build build/coursework-gui/dwr-study \
  --output artifacts/coursework-next-20261130/dwr-study
```

The output directory must be fresh. The driver redirects native processes'
temporary, home and XDG directories into it and runs one native solver thread.
Defaults are six adaptive levels and uniform divisions 8, 12, 16, 24 and 32.
`--levels`, `--uniform` and `--max-total-seconds` bound the work. A time budget
uses a conservative prediction before the next candidate; it is not a hard
execution deadline. A registered level limit is a valid stop reason.

`verification.json` version 1 exposes `trajectories.uniform`,
`trajectories.goal_left` and `trajectories.goal_right`. Each row records
`free_dofs`, `native_absolute_goal_errors` (left, right, in metres),
`native_signed_dwr_sum`, `native_enriched_goal_difference`, `geometry`, and
`cost`. `cost.wall_seconds` covers the current coarse and enriched pipeline;
`cost.cumulative_wall_seconds` includes predecessor candidates and one writer
build per independently run strategy. Native primal, both adjoints, enrichment,
assembly, independent validation, writing and extraction are included. Both
strategies pay for the same six native solves per level. This is an audited
comparison protocol, not the cheapest possible uniform solver configuration.
`cost.native_solver_seconds` separately sums native solver process times.

`comparisons` reports the actual closest free-DOF pairs, affordable uniform
histories at adaptive wall budgets, and first attainment of predeclared absolute
goal-error thresholds. Ratios and missing threshold attainments remain explicit;
they do not assert a runtime advantage. Peak memory is the maximum of sequential
native process RSS and the Python process lifetime high-water RSS. It is a
conservative process measurement, not isolated incremental memory per candidate.

Each `mesh-data/<name>.npz` contains `nodes`, `cells`, `displacement`,
`adjoint_left`, `adjoint_right`, `signed_local_contributions` and `marked_cells`.
The last two arrays identify the candidate's local evidence and marked parent
triangles. Mesh validation checks orientation, unit area and conforming edge
incidence; equivalent nodal force and moment are compared with independent
separable integration of the manufactured load. Boundary translations and free
equilibrium residuals are checked against the independent stiffness. Physical
input and executable/source hashes freeze the calculation identity.

After a complete run, export the common base mesh and both marking sets for a
viewer without a NumPy dependency:

```bash
python3 -I -B scripts/benchmark/goal-oriented-mesh/marker_view.py \
  artifacts/coursework-next-20261130/dwr-study/verification.json
```

This writes compact `mesh-marker-view.json` next to the report. It verifies both
NPZ hashes, common mesh identity, completion and target separation before
exporting `nodes`, `cells`, `goal_left`, `goal_right`, signed contributions and
the physical displacement field. The JSON carries the verification, source
payload and exporter hashes. Timings are individual workstation measurements;
concurrent workloads and process startup affect them.

Invalid goal location, stale baseline identity, insufficient budget and cancelled
candidate cases stop before a solve in the isolated numerical driver. These
negative cases do not test production Host approval or cancellation. Integration
into the application must preserve its existing approval and acceptance paths.
