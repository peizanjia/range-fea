#ifndef RMESH_ADAPTIVITY_H
#define RMESH_ADAPTIVITY_H

#include <rml_model.h>
#include <vector>

//! Equilibrium-residual guidance for static, Cartesian XY TRI1/TRI2/QUAD1 membranes.
//! This stiffness-weighted indicator is a heuristic, not a certified error bound.
namespace RMeshAdaptivity
{
//! Empty for the supported mechanical scope; results are checked by estimate().
QString eligibility(const RModel &source);

struct Estimate
{
    double relativeError = 0.0; //!< sqrt(indicatorEnergy / (2*strainEnergy)).
    double indicatorEnergy = 0.0; //!< Sum of squared element indicators, in joules.
    double strainEnergy = 0.0; //!< Integrated elastic strain energy, in joules.
    std::vector<uint> markedElements; //!< Original element IDs, descending indicator; ID breaks ties.
};

//! Recover FE stress from complete finite nodal displacement results.
//! TRI2 and QUAD1 use isoparametric derivatives (including physical Hessians), volume
//! equilibrium and curved-edge traction jumps. Carrier forces are represented
//! by edge tractions matching the native solver equivalent nodal loads
//! (P2 for TRI2, P1 for QUAD1). Distributed supports follow line/surface
//! conditions and complete boundary TRI2 traces within a single point group;
//! independent point restraints do not remove boundary traction residuals.
//! Curved-map residual integrals use numerical quadrature.
//! Dörfler marking selects the shortest sorted prefix carrying markingFraction
//! of indicatorEnergy. The fraction must be in (0,1]. An exactly zero indicator
//! needs no refinement; a nonzero indicator with zero strain energy is rejected.
//! Throws std::runtime_error for unsupported input or nonfinite arithmetic.
Estimate estimate(const RModel &solved, double markingFraction = 0.5);
}

#endif
