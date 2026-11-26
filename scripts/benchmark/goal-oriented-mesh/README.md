# Goal-oriented plane-strain refinement benchmark

This independent Python benchmark solves a manufactured small-strain, isotropic linear elasticity problem on a unit square with homogeneous Dirichlet data. It uses TRI3 elements, Gaussian quadrature and SciPy sparse direct solves. The two quantities of interest are smooth weighted averages of horizontal displacement near the left and right sides. The displacement consists of two localized Gaussian profiles tapered to zero at the boundary. Independent one-dimensional integration of the manufactured field gives reference outputs.

Each iteration solves the primal problem and both adjoints on the coarse mesh and on a uniformly subdivided nested enrichment. It computes the local signed goal contributions by applying the enriched residual to the fine adjoint minus the prolongated coarse adjoint. The global sum is checked against the enriched-minus-coarse output difference. The selected goal marks a bulk fraction of the absolute contributions. Adjacent triangles subdivide along shared marked edges to keep the mesh conforming. The benchmark checks orientation, area and edge incidence after refinement.

The JSON output records errors relative to the manufactured solution, sparse residuals, goal-estimator effectivity, degrees of freedom, and uniform comparison levels. The degree-of-freedom comparisons concern the accepted primal meshes. Each adaptive level also solves on an enriched mesh, so the size ratios do not measure total runtime savings. The enriched adjoint gives an estimator for this benchmark. Its effectivity is measured against the manufactured output.

Run from the checkout with NumPy and SciPy available in the chosen Python:

```bash
mkdir -p artifacts/goal-oriented-mesh
python3 -B scripts/benchmark/goal-oriented-mesh/benchmark.py \
  --output artifacts/goal-oriented-mesh/results.json
python3 -B -m unittest discover -s scripts/benchmark/goal-oriented-mesh -v
```

The benchmark implements the refinement and estimation method independently of Range FEA's native solver and GUI. The coursework geometry, multiple material regions, traction recovery, plasticity and geometric nonlinearity require separate validation.
