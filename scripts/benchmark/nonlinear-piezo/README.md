# Nonlinear piezo ROM benchmark

This Linux benchmark runs a one-mode ROM controller against the geometrically nonlinear native FE plant. It uses the production axial bridge, modal reduction, LQR/MPC implementation and accepted-step prepare/validate/commit path.

The synthetic model has two fixed anchor nodes and an apex at (0, 0.5, 0) m. A passive rod joins the left anchor to the apex, a piezo rod joins the right anchor, and a cable shares the left chord. Both apex X and Y are free, giving two full mechanical DOFs and one retained mode. The 1 N cable pretension has an explicitly balanced background load and an equilibrium working-point declaration. The common initial condition displaces the apex 0.1 m in Y with zero velocity. The cable can go slack and retension, while every FE trial updates chord directions, internal forces and the geometric tangent.

The material definitions are effective scalar laws for a synthetic numerical benchmark. The bridge records their provenance scope in each export. The 600 intervals of 0.01 s cover 6 s, with control every five FE intervals, ±3 V amplitude limits and a 10 V/s physical slew rate. Native feedback projects the full simulated FE state onto the selected mode. The LQR and MPC weights are explicit in the C++ source and exported configurations.

## Run

Use an existing compatible Linux build and a Python runtime with NumPy/SciPy.

```bash
python3 -B scripts/benchmark/nonlinear-piezo/run.py \
  --libraries build/linux-review \
  --build build/nonlinear-piezo-20261119 \
  --output artifacts/nonlinear-piezo-full-state-reproduction \
  --python artifacts/piezo-current-20261105/python/bin/python3
```

The runner reads compiler definitions from the selected library build and links its application, solver, model, base and TetGen archives. It records the build inputs, executable and Python inputs in `identities.json`. Choose a directory under `build/` and a fresh output directory under `artifacts/` for each native run. `--reuse-build` validates the executable and original build inputs against their stored hashes. `--verify-only` recomputes the reference histories from complete FE traces and writes a separate verification identity file.

## Evidence

Each case produces a complete accepted native CSV, a bridge export, an initial RBM model and two refined nonlinear replays. The refined runs hold the exact original accepted FE voltage over two and four smaller intervals. The comparison bypasses the controller and replays the exact original FE applied input. It measures FE time integration error with the input held identical.

An independent Python reference assembles the oblique scalar member forces directly and integrates them using RK4 at 64 and 128 subdivisions per original interval. Cable slack/taut transitions are included. Position and velocity errors are reported separately in metres and metres per second. The reference self-check has separate absolute budgets of 1e-8 m and 1e-7 m/s and must also resolve each finest native error by at least three orders of magnitude. Each native halving must reduce position and velocity errors to below 40% of the previous error.

The fixed full tangent comparison uses both mechanical DOFs and the exact applied native voltage with a matrix exponential. Its difference from the nonlinear reference measures geometry and cable-branch effects. The fixed one-mode replay under that same voltage measures the additional modal truncation effect.

The independent ROM feedback calculation uses the production Python reduction and LQR/MPC functions on its own reconstructed state. It includes the same amplitude and per-FE-step slew limits and exact zero-order-hold dynamics. The comparison records ROM decay and the native-versus-ROM requested-voltage difference at each control tick. Verification requires at least 30% Y-displacement RMS reduction in both the native and independent ROM histories for each tuned controller, and at least one taut and one slack cable state in every case. The full initial displacement has a component outside the selected mode, so the initial projection error is recorded.

`verification.json` summarizes the comparisons. The `*-comparison.csv` files retain the aligned nonlinear reference, native FE, fixed full tangent and fixed ROM displacements. The `*-independent-rom.csv` files retain the separate ROM-only feedback history.

The CSV `maxIterations` column is available for the pure-driver refined replay. A zero value in the main native history indicates that the accepted-step facade does not expose its Newton iteration count.

## Actuator-charge feedback

Pass `--sensor-only` to select charge output feedback and use a separate output directory. The two controlled cases use the existing `drive` port as a simulated charge sensor. The bridge sends its measured charge and the controller keeps the prior applied voltage. The controller starts from a zero modal estimate, corrects it once per 0.05 s control period, and predicts it over every 0.01 s FE interval with the actual slew-limited voltage.

```bash
python3 -B scripts/benchmark/nonlinear-piezo/run.py --sensor-only \
  --libraries build/linux-review \
  --build build/nonlinear-piezo-20261126-sensor \
  --output artifacts/nonlinear-piezo-charge-reproduction \
  --python artifacts/piezo-current-20261105/python/bin/python3
```

The observer subtracts the direct voltage term from the charge reading. Its modal process covariance has diagonal entries of 10⁻⁶, with a charge measurement covariance of 10⁻⁶ C². These are tuning parameters for the ideal synthetic readout. The sensor-only LQR uses a voltage effort weight of 0.025, selected after preliminary trials with the same synthetic oblique truss. MPC retains its 0.01 voltage effort weight. The LQR weight change needs to be accounted for in comparisons against the full-state-feedback run.

`*-observer.csv` records the left-boundary charge, innovation and corrected modal state at every native control tick. Verification independently computes charge from the current chord and applied voltage, then replays the estimator correction and prediction against the trace. The ROM-first reduction gate and the nonlinear native FE checks also apply to sensor-only runs. This mode uses an ideal charge readout with the synthetic scalar law. Real drive electronics, feedthrough calibration and measurement noise require separate validation.

## Frozen small/large disturbance study

`--small-disturbance` selects a 0.001 m initial apex Y displacement; omitting it
preserves the 0.1 m recipe. All members, the balanced workpoint, initial velocity,
observation point, 0.01 s FE grid, 0.05 s control grid, and 6 s window stay fixed.
Each fresh run writes `study-contract.json` before generating or comparing any
trajectory. Its free-response (`none`) gates are a fixed-full-tangent Y RMS
trajectory difference of at most 5% for the small disturbance, and at least 10%
for the large disturbance, normalized by the independent nonlinear Y RMS over
all 601 frames. Below a reference RMS of 1e-12 m, the predeclared absolute gap
budget is 1e-8 m. The small free response must keep the cable taut; the large
response must show slackening and retension. These gates qualify this synthetic
workpoint and window, not a general linearization bound.

```bash
python3 -B scripts/benchmark/nonlinear-piezo/run.py --small-disturbance \
  --libraries build/coursework-gui --build build/nonlinear-piezo-next-20261130 \
  --output artifacts/coursework-next-20261130/nonlinear-small \
  --python artifacts/piezo-current-20261105/python/bin/python3
```

The original CSV columns and case basenames are preserved. Native histories append
`amplitudeLimited` and `slewLimited` flags for every accepted interval. A row's
`appliedV` is held from the previous row's time to that row's time. Both the full
fixed tangent and one-mode fixed-tangent replay use precisely that voltage, not
the independent closed-loop ROM voltage. `*-controller-comparison.csv` records
the left-boundary FE state, previous applied voltage, actual first-interval
voltage, and independently reconstructed native request at every control tick.
The verification recomputes native feedback actions using the same production
controller functions against independently assembled modal projections or
nonlinear charge measurements. This validates input/state plumbing, limits and
hold timing; it is not a second independent controller optimization algorithm.

`verification.json` includes the normalized model gap, initial projection error,
limit counts, feedback reconstruction error and all original refinement metrics.
Step/time grids are checked exactly between native, refined and independent ROM
histories; the original grid is additionally checked against `step * dt`.
`identities.json` hashes the complete CSV, model, fixture, export, contract and
verification outputs as well as native build/Python inputs. Verification-only
reruns write `verification-identities.json` and leave the original run identity
available for comparison. The 100 mm sensor LQR retains its historical 0.025
voltage weight; the full-state LQR uses 0.01, so these are not a matched
single-factor feedback experiment.

## Classroom native-solver preview

Export a 20-step MPC model with charge feedback into a new artifacts directory:

```sh
python3 -B scripts/benchmark/nonlinear-piezo/run.py --libraries build/coursework-gui \
  --build build/coursework-nonlinear-preview --output artifacts/nonlinear-preview \
  --classroom-preview MPC --sensor-only
```

Open `mpc-initial.rbm` in Qt, then select **Check and solve** and confirm the native job. The two free FE degrees of freedom, one retained mode, 10 ms step and 50 ms control period match the full benchmark. Only this model's duration is shortened to 0.20 s. Use the verified six-second cases for RMS comparison. The export records the model and build identities in `identities.json`.
