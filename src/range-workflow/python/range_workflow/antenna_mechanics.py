"""Sparse clamped-antenna beam, cable, and coaxial d31 mechanics in SI units.

The file supplies the actual mesh and the stresses assigned at its archived
coordinates. Static equilibrium uses absolute internal forces, including the
voltage bias. Incremental dynamics are admitted only after that solve.
"""

from collections.abc import Mapping
from dataclasses import asdict, dataclass, field, replace
import json
from pathlib import Path

import numpy as np
from scipy import sparse
from scipy.sparse.linalg import splu


_EPSILON_0 = 8.8541878128e-12
_AXIAL = [0, 6]
_TORSION = [3, 9]
_BEND_Y = [1, 5, 7, 11]
_BEND_Z = [2, 4, 8, 10]
_END_DIFFERENCE = np.array([[1., -1.], [-1., 1.]])
_END_MASS = np.array([[2., 1.], [1., 2.]]) / 6
_I3 = np.eye(3)
_DEFAULT_AXIAL_ELEMENT = 437
_NATIVE_MECHANICS_SCHEMA = "range.coursework-antenna-mechanics/v1"


class AntennaMechanicsError(ValueError):
    """Invalid inputs or inadmissible clamped mechanical state."""


@dataclass(frozen=True)
class D31Properties:
    active_length_m: float = 0.06
    active_area_m2: float = np.pi * 0.01**2 / 4
    s11e_pa_inv: float = 16e-12
    d31_m_per_v: float = -180e-12
    electrode_spacing_m: float = 0.0002
    relative_permittivity_t: float = 1700.
    active_density_kg_m3: float = 7500.
    rod_area_m2: float = np.pi * 0.006**2 / 4
    rod_modulus_pa: float | None = None
    rod_density_kg_m3: float | None = None
    polarity: int = 1


@dataclass(frozen=True)
class D31Equivalent:
    stiffness: float
    coupling: float
    capacitance: float
    free_capacitance: float
    free_stroke_per_volt: float
    mass: float
    lengths: np.ndarray
    areas: np.ndarray
    densities: np.ndarray
    axial_mass: np.ndarray
    transverse_mass: np.ndarray


def _positive(value, name):
    if not np.isscalar(value) or not np.isfinite(value) or value <= 0:
        raise AntennaMechanicsError(f"{name} must be finite and positive")
    return float(value)


def condense_d31(length, rod_modulus, rod_density, properties=D31Properties()):
    """Eliminate both internal axial stations of the three-piece pushrod.

    With terminal stretch e, N = k e - g V and Q = g e + C_blocked V.
    The electrode layers are connected in parallel. Rod and stack masses
    are projected using the zero-voltage static shape in the axial direction.
    """
    p = properties
    active_length = _positive(p.active_length_m, "Active length")
    section_length = (length - active_length) / 2
    _positive(section_length, "End-rod length")
    rod_modulus = _positive(
        p.rod_modulus_pa if p.rod_modulus_pa is not None else rod_modulus,
        "End-rod modulus",
    )
    rod_density = _positive(
        p.rod_density_kg_m3 if p.rod_density_kg_m3 is not None else rod_density,
        "End-rod density",
    )
    active_area = _positive(p.active_area_m2, "Active area")
    rod_area = _positive(p.rod_area_m2, "End-rod area")
    active_density = _positive(p.active_density_kg_m3, "Active density")
    compliance_e = _positive(p.s11e_pa_inv, "Active compliance")
    spacing = _positive(p.electrode_spacing_m, "Electrode spacing")
    permittivity = _EPSILON_0 * _positive(
        p.relative_permittivity_t, "Relative permittivity"
    )
    if not np.isfinite(p.d31_m_per_v) or p.polarity not in (-1, 1):
        raise AntennaMechanicsError("d31 must be finite and polarity must be +1 or -1")
    if permittivity - p.d31_m_per_v**2 / compliance_e <= 0:
        raise AntennaMechanicsError("Active constant-strain permittivity is not positive")

    lengths = np.array([section_length, active_length, section_length])
    areas = np.array([rod_area, active_area, rod_area])
    densities = np.array([rod_density, active_density, rod_density])
    stiffnesses = areas / lengths * [rod_modulus, 1 / compliance_e, rod_modulus]
    compliance = 1 / stiffnesses
    stiffness = 1 / compliance.sum()
    axial_stations = np.r_[0., np.cumsum(compliance) * stiffness]
    transverse_stations = np.r_[0., np.cumsum(lengths) / length]
    axial_map = np.column_stack((1 - axial_stations, axial_stations))
    transverse_map = np.column_stack((1 - transverse_stations, transverse_stations))
    mass4 = np.zeros((4, 4))
    masses = densities * areas * lengths
    for i, piece_mass in enumerate(masses):
        mass4[i:i + 2, i:i + 2] += piece_mass * _END_MASS

    stroke = p.polarity * active_length * p.d31_m_per_v / spacing
    coupling = stiffness * stroke
    free_capacitance = permittivity * active_area * active_length / spacing**2
    blocked_capacitance = free_capacitance - coupling * stroke
    return D31Equivalent(
        stiffness=stiffness, coupling=coupling, capacitance=blocked_capacitance,
        free_capacitance=free_capacitance, free_stroke_per_volt=stroke,
        mass=float(masses.sum()), lengths=lengths, areas=areas, densities=densities,
        axial_mass=axial_map.T @ mass4 @ axial_map,
        transverse_mass=transverse_map.T @ mass4 @ transverse_map,
    )


def _frame(axis):
    reference = np.array([0., 1., 0.]) if abs(axis[2]) > 0.9 else _I3[2]
    local_z = np.cross(axis, reference)
    local_z /= np.linalg.norm(local_z)
    return np.stack((axis, np.cross(local_z, axis), local_z))


def _embed(matrix, rows, block):
    matrix[np.ix_(rows, rows)] = block


def _beam_matrices(length, axis, e, shear, area, iy, iz, torsion, density):
    """Euler-Bernoulli material stiffness, consistent mass and unit-load Kg."""
    x = length
    x2 = x * x
    flexure = np.array([
        [12., 6*x, -12., 6*x],
        [6*x, 4*x2, -6*x, 2*x2],
        [-12., -6*x, 12., -6*x],
        [6*x, 2*x2, -6*x, 4*x2],
    ])
    mass = np.array([
        [156., 22*x, 54., -13*x],
        [22*x, 4*x2, 13*x, -3*x2],
        [54., 13*x, 156., -22*x],
        [-13*x, -3*x2, -22*x, 4*x2],
    ]) / 420
    geometric = np.array([
        [6/5, x/10, -6/5, x/10],
        [x/10, 2*x2/15, -x/10, -x2/30],
        [-6/5, -x/10, 6/5, -x/10],
        [x/10, -x2/30, -x/10, 2*x2/15],
    ]) / x
    # Local rotation about +y has the opposite sign to the z-deflection slope.
    slope_sign = np.outer([1., -1., 1., -1.], [1., -1., 1., -1.])
    local_k = np.zeros((12, 12))
    local_m = np.zeros((12, 12))
    local_g = np.zeros((12, 12))
    _embed(local_k, _TORSION, shear * torsion / x * _END_DIFFERENCE)
    _embed(local_k, _BEND_Y, e * iz / x**3 * flexure)
    _embed(local_k, _BEND_Z, e * iy / x**3 * flexure * slope_sign)
    _embed(local_m, _AXIAL, density * area * x * _END_MASS)
    _embed(local_m, _TORSION, density * torsion * x * _END_MASS)
    _embed(local_m, _BEND_Y, density * area * x * mass)
    _embed(local_m, _BEND_Z, density * area * x * mass * slope_sign)
    _embed(local_g, _BEND_Y, geometric)
    _embed(local_g, _BEND_Z, geometric * slope_sign)
    transform = np.kron(np.eye(4), _frame(axis))
    return tuple(
        transform.T @ matrix @ transform for matrix in (local_k, local_m, local_g)
    )


def _cartridge_mass_with_guide(length, axis, cartridge):
    """Interpolate cartridge mass on a beam guide, using its actual ρA and ρJ."""
    local_mass = np.zeros((12, 12))
    _embed(local_mass, _AXIAL, cartridge.axial_mass)
    signs = np.array([1., -1., 1., -1.])
    points = np.array([-0.8611363115940526, -0.3399810435848563,
                       0.3399810435848563, 0.8611363115940526])
    weights = np.array([0.3478548451374539, 0.6521451548625461,
                        0.6521451548625461, 0.3478548451374539])
    end = 0.
    for piece_length, area, density in zip(
        cartridge.lengths, cartridge.areas, cartridge.densities, strict=True
    ):
        start = end
        end += piece_length
        s = (start + (points + 1) * piece_length / 2) / length
        scale = weights * piece_length / 2
        cubic = np.stack((
            1 - 3*s**2 + 2*s**3, length * (s - 2*s**2 + s**3),
            3*s**2 - 2*s**3, length * (s**3 - s**2),
        ), axis=1)
        linear = np.stack((1 - s, s), axis=1)
        # Polar second moment of the equivalent solid circular section.
        polar_moment = area**2 / (2 * np.pi)
        local_mass[np.ix_(_TORSION, _TORSION)] += (
            density * polar_moment * (linear.T * scale) @ linear
        )
        transverse_mass = density * area * (cubic.T * scale) @ cubic
        local_mass[np.ix_(_BEND_Y, _BEND_Y)] += transverse_mass
        local_mass[np.ix_(_BEND_Z, _BEND_Z)] += transverse_mass * np.outer(signs, signs)
    transform = np.kron(np.eye(4), _frame(axis))
    return transform.T @ local_mass @ transform


@dataclass(frozen=True)
class _Scatter:
    dofs: np.ndarray
    size: int
    rows: np.ndarray = field(init=False, repr=False)
    cols: np.ndarray = field(init=False, repr=False)

    def __post_init__(self):
        count = self.dofs.shape[1]
        object.__setattr__(self, "rows", np.repeat(self.dofs, count, axis=1).ravel())
        object.__setattr__(self, "cols", np.tile(self.dofs, (1, count)).ravel())

    def matrix(self, blocks):
        result = sparse.csr_matrix(
            (blocks.ravel(), (self.rows, self.cols)), shape=(self.size, self.size),
        )
        result.eliminate_zeros()
        return result

    def vector(self, values):
        return np.bincount(self.dofs.ravel(), weights=values.ravel(), minlength=self.size)


def _difference(conn, coords):
    return coords[conn[:, 1]] - coords[conn[:, 0]]


def _directions(difference):
    length = np.linalg.norm(difference, axis=1)
    if np.any(length <= 0) or not np.isfinite(length).all():
        raise AntennaMechanicsError("Element endpoint distance must be finite and positive")
    return length, difference / length[:, None]


def _chord_kinematics(dofs, displacement, difference, reference_length):
    element_u = displacement[dofs]
    relative = element_u[:, 3:] - element_u[:, :3]
    length, axis = _directions(difference + relative)
    # This expression for length change avoids subtracting nearby long chords.
    extension = np.einsum("ij,ij->i", 2 * difference + relative, relative)
    extension /= length + reference_length
    return length, axis, extension


def _chord_state(scatter, displacement, difference, reference_length, stiffness,
                 initial_force, voltage_force, tension_only, tangent):
    length, axis, extension = _chord_kinematics(
        scatter.dofs, displacement, difference, reference_length,
    )
    force = initial_force + stiffness * extension - voltage_force
    if tension_only:
        axial_stiffness = np.where(force > 0, stiffness, 0.)
        force = np.maximum(force, 0.)
    else:
        axial_stiffness = stiffness
    gradient = np.column_stack((-axis, axis))
    force_vector = scatter.vector(force[:, None] * gradient)
    matrix = None
    if tangent:
        axial = axis[:, :, None] * axis[:, None, :]
        gradient_block = (
            axial_stiffness[:, None, None] * axial +
            (force / length)[:, None, None] * (_I3 - axial)
        )
        blocks = np.empty((len(axis), 6, 6))
        blocks[:, :3, :3] = gradient_block
        blocks[:, 3:, 3:] = gradient_block
        blocks[:, :3, 3:] = -gradient_block
        blocks[:, 3:, :3] = -gradient_block
        matrix = scatter.matrix(blocks)
    return force_vector, matrix, force, axis, extension


@dataclass
class _MechanicalState:
    beam: _Scatter
    k_flex: np.ndarray
    geometric: np.ndarray
    beam_axial: np.ndarray
    beam_stiffness: np.ndarray
    beam_preload: np.ndarray
    cable: _Scatter
    cable_difference: np.ndarray
    cable_length: np.ndarray
    cable_stiffness: np.ndarray
    cable_preload: np.ndarray
    rod: _Scatter
    rod_difference: np.ndarray
    rod_length: np.ndarray
    rod_stiffness: np.ndarray
    rod_preload: np.ndarray
    coupling: np.ndarray
    guide_stiffness: sparse.csr_matrix

    def cable_state(self, displacement, tangent=False):
        return _chord_state(
            self.cable, displacement, self.cable_difference, self.cable_length,
            self.cable_stiffness, self.cable_preload, 0., True, tangent,
        )

    def rod_state(self, displacement, voltage, tangent=False):
        return _chord_state(
            self.rod, displacement, self.rod_difference, self.rod_length,
            self.rod_stiffness, self.rod_preload, self.coupling * voltage,
            False, tangent,
        )

    def internal(self, displacement, voltage, tangent=True):
        beam_u = displacement[self.beam.dofs]
        geo_u = np.einsum("eij,ej->ei", self.geometric, beam_u)
        extension = np.einsum("ei,ei->e", self.beam_axial + geo_u / 2, beam_u)
        beam_force = self.beam_preload + self.beam_stiffness * extension
        h = self.beam_axial + geo_u
        flexure = np.einsum("eij,ej->ei", self.k_flex, beam_u)
        beam_vector = self.beam.vector(flexure + beam_force[:, None] * h)
        cable_vector, cable_k, cable_force, _, _ = self.cable_state(displacement, tangent)
        rod_vector, rod_k, rod_force, _, _ = self.rod_state(displacement, voltage, tangent)
        result = beam_vector + cable_vector + rod_vector + self.guide_stiffness @ displacement

        matrix = None
        if tangent:
            beam_k = (
                self.k_flex + self.beam_stiffness[:, None, None] * h[:, :, None] * h[:, None, :]
                + beam_force[:, None, None] * self.geometric
            )
            matrix = self.beam.matrix(beam_k) + cable_k + rod_k + self.guide_stiffness
            matrix = ((matrix + matrix.T) * 0.5).tocsr()
        return result, matrix, cable_force, beam_force, rod_force


def _validate_indices(array, name, shape, limit):
    if array.shape != shape or array.dtype.kind not in "iu":
        raise AntennaMechanicsError(f"{name} must be an integer array with shape {shape}")
    if np.any(array < 0) or np.any(array >= limit):
        raise AntennaMechanicsError(f"{name} has an index outside the model")
    return array.astype(np.int64, copy=False)


def _load_geometry(path):
    path = Path(path)
    if path.suffix.lower() == ".json":
        g = _decode_native_mechanics(json.loads(path.read_text(encoding="utf-8")))
    else:
        with np.load(path, allow_pickle=False) as model:
            g = {name: model[name] for name in model.files}
    coords = g["coords"]
    if coords.ndim != 2 or coords.shape[1] != 3 or not np.isfinite(coords).all():
        raise AntennaMechanicsError("coords must be an n×3 finite array")
    for prefix, names in (
        ("beam", ("E", "G", "A", "Iy", "Iz", "J", "rho", "N0")),
        ("cable", ("E", "A", "rho", "T0")),
    ):
        conn_key = f"{prefix}_conn"
        count = len(g[conn_key])
        g[conn_key] = _validate_indices(g[conn_key], conn_key, (count, 2), len(coords))
        ids = g[f"{prefix}_ids"]
        if (
            ids.shape != (count,) or ids.dtype.kind not in "iu"
            or np.any(ids < 1) or len(np.unique(ids)) != count
        ):
            raise AntennaMechanicsError(f"Invalid {prefix} physical element IDs")
        for name in names:
            key = f"{prefix}_{name}"
            values = g[key]
            if values.shape != (count,) or not np.isfinite(values).all():
                raise AntennaMechanicsError(f"Invalid element values in {key}")
            if name not in ("N0", "T0") and np.any(values <= 0):
                raise AntennaMechanicsError(f"{key} must be positive")
            if name == "T0" and np.any(values < 0):
                raise AntennaMechanicsError("Reference cable forces must be nonnegative")
    g["fixed_nodes"] = _validate_indices(g["fixed_nodes"], "fixed_nodes", (1,), len(coords))
    g["hammer_node"] = _validate_indices(g["hammer_node"], "hammer_node", (), len(coords))
    point_mass = g["point_mass"]
    if (
        point_mass.shape != (len(coords),) or not np.isfinite(point_mass).all()
        or np.any(point_mass < 0)
    ):
        raise AntennaMechanicsError("Invalid point masses")
    return g


def _decode_native_mechanics(model):
    if not isinstance(model, dict) or model.get("schema") != _NATIVE_MECHANICS_SCHEMA:
        raise AntennaMechanicsError("Unsupported antenna native mechanics schema")
    fields = {
        "coords", "beam_conn", "beam_ids", "beam_groups", "beam_E", "beam_G", "beam_A",
        "beam_Iy", "beam_Iz", "beam_J", "beam_rho", "beam_N0", "cable_conn", "cable_ids",
        "cable_groups", "cable_E", "cable_A", "cable_rho", "cable_T0", "point_mass",
        "fixed_nodes", "hammer_node", "hammer_direction", "front_nodes", "front_weights",
        "front_normals", "selectable_beam_ids", "gauge_beam_ids", "gauge_lengths",
    }
    missing = fields - model.keys()
    if missing:
        raise AntennaMechanicsError(f"Missing native antenna field {sorted(missing)[0]}")
    indices = {
        "beam_conn", "beam_ids", "cable_conn", "cable_ids", "fixed_nodes", "hammer_node",
        "front_nodes", "selectable_beam_ids", "gauge_beam_ids",
    }
    groups = {"beam_groups", "cable_groups"}
    g = {}
    for name in sorted(fields):
        try:
            array = np.asarray(model[name])
        except ValueError as error:
            raise AntennaMechanicsError(f"{name} is not a rectangular array") from error
        kinds = "U" if name in groups else "iu" if name in indices else "iuf"
        if array.dtype.kind not in kinds:
            raise AntennaMechanicsError(f"Invalid data type for native antenna field {name}")
        g[name] = array if name in groups or name in indices else array.astype(np.float64, copy=False)
    for prefix in ("beam", "cable"):
        if g[f"{prefix}_groups"].shape != g[f"{prefix}_ids"].shape:
            raise AntennaMechanicsError(f"Invalid native antenna {prefix} groups")
    return g


def _physical_ids(settings, name, available):
    values = settings.get(name, [_DEFAULT_AXIAL_ELEMENT])
    if not isinstance(values, (list, tuple, np.ndarray)):
        raise AntennaMechanicsError(f"{name} must be an array of physical beam IDs")
    if any(type(value) is bool or not isinstance(value, (int, np.integer)) for value in values):
        raise AntennaMechanicsError(f"{name} must contain positive integer IDs")
    ids = tuple(int(value) for value in values)
    if len(ids) != len(set(ids)) or any(value not in available for value in ids):
        raise AntennaMechanicsError(f"{name} contains a duplicate or unknown physical beam ID")
    return ids


def _unit_direction(settings, name):
    value = np.asarray(settings.get(name, [0., 0., 1.]), dtype=float)
    if value.shape != (3,):
        raise AntennaMechanicsError(f"{name} must be a three-component vector")
    scaled = value / _positive(np.max(np.abs(value)), name)
    return scaled / np.linalg.norm(scaled)


def _select_node(settings, name, default, count):
    value = settings.get(name, default + 1)
    if type(value) is bool or not isinstance(value, (int, np.integer)) or not 1 <= value <= count:
        raise AntennaMechanicsError(f"{name} must be a physical node ID from 1 to {count}")
    return int(value) - 1


def _reduce(matrix, free):
    return matrix[free, :][:, free].tocsr()


def _solve_equilibrium(state, free, bias_voltage, tolerance, progress):
    """Solve the intact absolute system with zero external mechanical load."""
    q = np.zeros(state.beam.size)
    residual_history = []
    for iteration in range(28):
        internal, tangent, cable_force, beam_force, rod_force = state.internal(q, bias_voltage)
        residual = internal[free]
        norm = float(np.linalg.norm(residual))
        residual_history.append(norm)
        if progress is not None:
            progress("equilibrium", min(0.92, 0.18 * (iteration + 1)),
                     f"Equilibrium iteration {iteration}, generalized residual {norm:.6g}")
        if norm <= tolerance:
            return q, internal, tangent, cable_force, beam_force, rod_force, residual_history
        try:
            factor = splu(
                _reduce(tangent, free).tocsc(), permc_spec="MMD_AT_PLUS_A",
            )
            step = factor.solve(-residual)
        except RuntimeError as error:
            raise AntennaMechanicsError(
                f"Singular static tangent at equilibrium iteration {iteration}"
            ) from error
        if not np.isfinite(step).all():
            raise AntennaMechanicsError("Static equilibrium produced a nonfinite Newton step")
        for exponent in range(15):
            trial = q.copy()
            trial[free] += step / 2**exponent
            internal_trial = state.internal(trial, bias_voltage, tangent=False)[0]
            if np.linalg.norm(internal_trial[free]) < norm:
                q = trial
                break
        else:
            break
    raise AntennaMechanicsError(
        f"Absolute free-DOF equilibrium residual {residual_history[-1]:.6g} "
        f"exceeds tolerance {tolerance:.6g}"
    )


def _stability(matrix, label):
    """Screen positive definiteness by symmetric, unpivoted scaled elimination."""
    diagonals = matrix.diagonal()
    if np.any(diagonals <= 0):
        raise AntennaMechanicsError(f"{label} has a nonpositive diagonal")
    scale = sparse.diags(1 / np.sqrt(diagonals))
    scaled = (scale @ matrix @ scale).tocsc()
    try:
        factor = splu(
            scaled, permc_spec="MMD_AT_PLUS_A", diag_pivot_thresh=0,
            options={"SymmetricMode": True, "Equil": False},
        )
    except RuntimeError as error:
        raise AntennaMechanicsError(f"{label} is singular") from error
    smallest = float(factor.U.diagonal().min())
    if not np.array_equal(factor.perm_r, factor.perm_c) or smallest <= 1e-12:
        raise AntennaMechanicsError(
            f"{label} failed the symmetric positive-definiteness screen "
            f"(minimum scaled pivot {smallest:.6g})"
        )
    return smallest


def _surface_operator(g, positions, translation, free):
    nodes = g["front_nodes"]
    nodes = _validate_indices(nodes, "front_nodes", (len(nodes),), len(positions))
    weights = g["front_weights"]
    normals = g["front_normals"]
    if not len(nodes):
        return sparse.csr_matrix((0, len(free))), None
    if (
        weights.shape != (len(nodes),) or not np.isfinite(weights).all()
        or np.any(weights <= 0) or normals.shape != (len(nodes), 3)
        or not np.allclose(np.linalg.norm(normals, axis=1), 1.)
    ):
        raise AntennaMechanicsError("Invalid reflector tributary weights or normals")
    surface = sparse.csr_matrix(
        (normals.ravel(), (np.repeat(np.arange(len(nodes)), 3), translation[nodes].ravel())),
        shape=(len(nodes), len(positions) * 3),
    )
    # Translations occupy the first 3*n entries. Expand with zero rotations.
    n_full = max(surface.shape[1], int(free.max()) + 1)
    if n_full > surface.shape[1]:
        surface.resize((len(nodes), n_full))
    weights = weights / weights.sum()
    reference = positions[nodes]
    centered = reference - weights @ reference
    rigid = np.empty((len(nodes), 3, 6))
    rigid[:, :, :3] = _I3
    rigid[:, :, 3:] = np.cross(_I3[None, :, :], centered[:, None, :]).transpose(0, 2, 1)
    weighted_rigid = rigid.reshape(-1, 6) * np.repeat(np.sqrt(weights), 3)[:, None]
    fit = np.linalg.pinv(weighted_rigid)
    return surface[:, free].tocsr(), (nodes, weights, normals, rigid, fit)


@dataclass
class Assembly:
    K: sparse.csr_matrix
    M: sparse.csr_matrix
    B: np.ndarray
    H: np.ndarray
    f: np.ndarray
    force_basis: np.ndarray
    observation: np.ndarray
    surface: sparse.csr_matrix
    geometry: dict
    equilibrium: np.ndarray
    coordinates_equilibrium: np.ndarray
    bias_voltage: np.ndarray
    capacitance: np.ndarray
    cable_reference_tension: np.ndarray
    actuator_ids: tuple
    sensor_ids: tuple
    summary: dict
    translational_dofs: np.ndarray
    _state: _MechanicalState = field(repr=False)
    _free: np.ndarray = field(repr=False)
    _q0: np.ndarray = field(repr=False)
    _residual: np.ndarray = field(repr=False)
    _rod_extension: np.ndarray = field(repr=False)
    _sensor_dofs: np.ndarray = field(repr=False)
    _sensor_difference: np.ndarray = field(repr=False)
    _sensor_length: np.ndarray = field(repr=False)
    _sensor_gauge: np.ndarray = field(repr=False)
    _surface_fit: tuple | None = field(repr=False)

    def _increment_full(self, displacement):
        values = np.asarray(displacement, dtype=float)
        if values.shape != self.equilibrium.shape or not np.isfinite(values).all():
            raise AntennaMechanicsError("Displacement must have one finite entry per free DOF")
        result = np.zeros_like(self._q0)
        result[self._free] = values
        return result

    def node_displacements(self, displacement):
        """Return incremental translations in physical-node order."""
        return self._increment_full(displacement)[:self.geometry["coords"].size].reshape(-1, 3)

    def sensor_strain(self, displacement):
        """Recover the exact sensor chord extension per equilibrium gauge length."""
        increment = self._increment_full(displacement)
        _, _, extension = _chord_kinematics(
            self._sensor_dofs, increment, self._sensor_difference, self._sensor_length,
        )
        return extension / self._sensor_gauge

    def cable_tension(self, displacement):
        """Recover tension-only member forces using the current nodal geometry."""
        total = self._q0 + self._increment_full(displacement)
        state = self._state
        _, _, extension = _chord_kinematics(
            state.cable.dofs, total, state.cable_difference, state.cable_length,
        )
        return np.maximum(state.cable_preload + state.cable_stiffness * extension, 0.)

    def _actuator_values(self, voltage, field_name):
        try:
            result = np.broadcast_to(np.asarray(voltage, dtype=float), self.bias_voltage.shape)
        except ValueError as error:
            raise AntennaMechanicsError(f"{field_name} must have one value per actuator") from error
        if not np.isfinite(result).all():
            raise AntennaMechanicsError(f"{field_name} must be finite")
        return result

    def charge(self, displacement, increment_voltage):
        """Incremental terminal charge; its reference derivative is B transpose."""
        q = self._q0 + self._increment_full(displacement)
        delta_v = self._actuator_values(increment_voltage, "Voltage increment")
        state = self._state
        _, _, extension = _chord_kinematics(state.rod.dofs, q, state.rod_difference, state.rod_length)
        return self.capacitance * delta_v + state.coupling * (extension - self._rod_extension)

    def current(self, displacement, velocity, voltage_rate):
        """Terminal current at the current rod chord, in A."""
        q = self._q0 + self._increment_full(displacement)
        state = self._state
        _, axis, _ = _chord_kinematics(state.rod.dofs, q, state.rod_difference, state.rod_length)
        endpoint_velocity = self._increment_full(velocity)[state.rod.dofs]
        relative_velocity = endpoint_velocity[:, 3:] - endpoint_velocity[:, :3]
        extension_rate = np.einsum("ij,ij->i", axis, relative_velocity)
        voltage_rate = self._actuator_values(voltage_rate, "Voltage rate")
        return self.capacitance * voltage_rate + state.coupling * extension_rate

    def _restoring_response(self, displacement, increment_voltage, *, tangent):
        total = self._q0 + self._increment_full(displacement)
        voltage = self.bias_voltage
        if increment_voltage is not None:
            voltage = voltage + self._actuator_values(increment_voltage, "Voltage increment")
        force, matrix, _, _, _ = self._state.internal(total, voltage, tangent=tangent)
        return force[self._free] - self._residual[self._free], matrix

    def restoring_force(self, displacement, increment_voltage=None):
        """Evaluate the exact incremental internal force without assembling a tangent."""
        return self._restoring_response(displacement, increment_voltage, tangent=False)[0]

    def restoring_force_and_tangent(self, displacement, increment_voltage=None):
        """Incremental internal force with optional voltage increment and consistent tangent."""
        force, matrix = self._restoring_response(displacement, increment_voltage, tangent=True)
        return force, _reduce(matrix, self._free)

    def surface_error(self, displacement):
        """Area-weighted normal RMS in m after fitting rigid translation and rotation."""
        if self._surface_fit is None:
            return 0.
        nodes, weights, normals, rigid, fit = self._surface_fit
        movement = self.node_displacements(displacement)[nodes]
        rigid_motion = fit @ (movement * np.sqrt(weights)[:, None]).ravel()
        residual = movement - rigid @ rigid_motion
        normal_residual = np.einsum("ij,ij->i", normals, residual)
        return float(np.sqrt(weights @ normal_residual**2))


def assemble(model_path, settings=None, progress=None):
    """Assemble the clamped model, solve its working point and define its ports."""
    settings = {} if settings is None else settings
    if not isinstance(settings, Mapping):
        raise AntennaMechanicsError("Antenna settings must be a mapping")
    g = _load_geometry(model_path)
    coords = g["coords"]
    count = len(coords)
    scale = _positive(settings.get("preload_scale", 1.), "Preload scale")
    tolerance = _positive(
        settings.get("equilibrium_tolerance", 1e-6), "Equilibrium tolerance",
    )
    replacement_kind = settings.get("replacement", "axial_only")
    if replacement_kind not in ("axial_only", "axial_with_guide"):
        raise AntennaMechanicsError("replacement must be axial_only or axial_with_guide")
    with_guide = replacement_kind == "axial_with_guide"
    beam_rows = {value: i for i, value in enumerate(g["beam_ids"])}
    actuator_ids = _physical_ids(settings, "actuator_ids", beam_rows)
    sensor_ids = _physical_ids(settings, "sensor_ids", beam_rows)
    actuator_rows = np.array([beam_rows[value] for value in actuator_ids], dtype=int)
    if "beam_groups" in g and np.any(g["beam_groups"][actuator_rows] != "antenna_truss_beam"):
        raise AntennaMechanicsError("Actuator element IDs must belong to the antenna ring")
    sensor_rows = np.array([beam_rows[value] for value in sensor_ids], dtype=int)
    active_mask = np.isin(g["beam_ids"], actuator_ids)
    ordinary_rows = np.flatnonzero(~active_mask)
    rod_conn = g["beam_conn"][actuator_rows]
    remaining_conn = g["beam_conn"][ordinary_rows]
    beam_nodes = np.unique(g["beam_conn"] if with_guide else remaining_conn)
    fixed = int(g["fixed_nodes"][0])
    if fixed not in beam_nodes:
        raise AntennaMechanicsError("The fixed elbow must belong to a beam with six DOFs")

    if progress is not None:
        progress("assembly", 0.1, "Assembling beam, cable and coaxial actuator elements")
    translation = np.arange(count * 3).reshape(-1, 3)
    rotation = np.full((count, 3), -1, dtype=int)
    rotation[beam_nodes] = count * 3 + np.arange(len(beam_nodes) * 3).reshape(-1, 3)
    n_full = (count + len(beam_nodes)) * 3
    node_dofs = np.column_stack((translation, rotation))
    clamped = node_dofs[fixed]
    free = np.setdiff1d(np.arange(n_full), clamped)
    all_to_free = np.full(n_full, -1, dtype=int)
    all_to_free[free] = np.arange(len(free))

    try:
        properties = replace(D31Properties(), **settings.get("actuator", {}))
        voltage = np.broadcast_to(
            np.asarray(settings.get("bias_voltage_v", 0.), dtype=float), (len(actuator_ids),),
        ).copy()
    except (TypeError, ValueError) as error:
        raise AntennaMechanicsError(f"Invalid actuator properties or bias voltages: {error}") from error
    if not np.isfinite(voltage).all():
        raise AntennaMechanicsError("Bias voltage must be finite")
    beam_difference = _difference(g["beam_conn"], coords)
    beam_length, beam_axis = _directions(beam_difference)
    cable_difference = _difference(g["cable_conn"], coords)
    cable_length, _ = _directions(cable_difference)
    axial_beam = np.column_stack((
        -beam_axis, np.zeros_like(beam_axis), beam_axis, np.zeros_like(beam_axis),
    ))
    passive_matrices = np.asarray([
        _beam_matrices(
            beam_length[i], beam_axis[i], g["beam_E"][i], g["beam_G"][i],
            g["beam_A"][i], g["beam_Iy"][i], g["beam_Iz"][i],
            g["beam_J"][i], g["beam_rho"][i],
        ) for i in ordinary_rows
    ]).reshape(-1, 3, 12, 12)
    beam_scatter = _Scatter(node_dofs[remaining_conn].reshape(-1, 12), n_full)
    cable_scatter = _Scatter(translation[g["cable_conn"]].reshape(-1, 6), n_full)
    rod_scatter = _Scatter(translation[rod_conn].reshape(-1, 6), n_full)
    cartridges = [
        condense_d31(beam_length[i], g["beam_E"][i], g["beam_rho"][i], properties)
        for i in actuator_rows
    ]

    cable_mass = g["cable_rho"] * g["cable_A"] * cable_length
    cable_blocks = cable_mass[:, None, None] * np.kron(_END_MASS, _I3)
    total_mass = (
        beam_scatter.matrix(passive_matrices[:, 1]) + cable_scatter.matrix(cable_blocks)
        + sparse.diags(np.r_[np.repeat(g["point_mass"], 3), np.zeros(len(beam_nodes) * 3)])
    )
    guide_k = sparse.csr_matrix((n_full, n_full))
    if with_guide:
        guide = _Scatter(node_dofs[rod_conn].reshape(-1, 12), n_full)
        guide_blocks = []
        rod_mass_blocks = []
        for i, cartridge in zip(actuator_rows, cartridges, strict=True):
            k_flex, _, _ = _beam_matrices(
                beam_length[i], beam_axis[i], g["beam_E"][i], g["beam_G"][i],
                g["beam_A"][i], g["beam_Iy"][i], g["beam_Iz"][i], g["beam_J"][i], 0.,
            )
            guide_blocks.append(k_flex)
            rod_mass_blocks.append(
                _cartridge_mass_with_guide(beam_length[i], beam_axis[i], cartridge)
            )
        guide_k = guide.matrix(np.asarray(guide_blocks).reshape(-1, 12, 12))
        total_mass += guide.matrix(np.asarray(rod_mass_blocks).reshape(-1, 12, 12))
    else:
        rod_mass_blocks = []
        for i, cartridge in zip(actuator_rows, cartridges, strict=True):
            axial_projector = np.outer(beam_axis[i], beam_axis[i])
            rod_mass_blocks.append(
                np.kron(cartridge.axial_mass, axial_projector)
                + np.kron(cartridge.transverse_mass, _I3 - axial_projector)
            )
        total_mass += rod_scatter.matrix(np.asarray(rod_mass_blocks).reshape(-1, 6, 6))

    cable_preload = scale * g["cable_T0"]
    cable_ea = g["cable_E"] * g["cable_A"]
    # L_rest = L_archive/(1 + T_archive/EA), k=EA/L_rest.
    cable_stiffness = (cable_ea + cable_preload) / cable_length
    state = _MechanicalState(
        beam=beam_scatter, k_flex=passive_matrices[:, 0],
        geometric=passive_matrices[:, 2], beam_axial=axial_beam[ordinary_rows],
        beam_stiffness=(g["beam_E"] * g["beam_A"] / beam_length)[ordinary_rows],
        beam_preload=scale * g["beam_N0"][ordinary_rows], cable=cable_scatter,
        cable_difference=cable_difference, cable_length=cable_length,
        cable_stiffness=cable_stiffness, cable_preload=cable_preload, rod=rod_scatter,
        rod_difference=beam_difference[actuator_rows], rod_length=beam_length[actuator_rows],
        rod_stiffness=np.array([c.stiffness for c in cartridges]),
        rod_preload=scale * g["beam_N0"][actuator_rows],
        coupling=np.array([c.coupling for c in cartridges]), guide_stiffness=guide_k,
    )
    q0, residual, tangent, cable_forces, beam_forces, rod_forces, history = _solve_equilibrium(
        state, free, voltage, tolerance, progress,
    )
    if progress is not None:
        progress("equilibrium", 0.96, "Screening the clamped tangent and mass matrices")
    stiffness = _reduce(tangent, free)
    mass = _reduce(((total_mass + total_mass.T) * 0.5).tocsr(), free)
    pivot_k = _stability(stiffness, "Clamped working-point tangent")
    pivot_m = _stability(mass, "Clamped mass matrix")
    equilibrium_positions = coords + q0[translation]

    _, _, _, rod_axis, rod_extension = state.rod_state(q0, voltage)
    b_full = np.zeros((n_full, len(actuator_ids)))
    b_local = state.coupling[:, None] * np.column_stack((-rod_axis, rod_axis))
    b_full[rod_scatter.dofs, np.arange(len(actuator_ids))[:, None]] = b_local
    sensor_conn = g["beam_conn"][sensor_rows]
    sensor_dofs = translation[sensor_conn].reshape(-1, 6)
    sensor_difference = _difference(sensor_conn, equilibrium_positions)
    sensor_length, sensor_axis = _directions(sensor_difference)
    gauge_by_id = dict(zip(g["gauge_beam_ids"], g["gauge_lengths"], strict=True))
    archive_gauge = np.array([
        _positive(gauge_by_id.get(value, beam_length[i]), "Axial gauge length")
        for value, i in zip(sensor_ids, sensor_rows, strict=True)
    ])
    # Carry the gauge's archived calibration to the biased equilibrium.
    gauge = archive_gauge * (sensor_length / beam_length[sensor_rows])
    h_full = np.zeros((len(sensor_ids), n_full))
    h_full[np.arange(len(sensor_ids))[:, None], sensor_dofs] = (
        np.column_stack((-sensor_axis, sensor_axis)) / gauge[:, None]
    )

    hammer = _select_node(settings, "hammer_node_id", int(g["hammer_node"]), count)
    observation_node = _select_node(settings, "observation_node_id", hammer, count)
    if fixed in (hammer, observation_node):
        raise AntennaMechanicsError("Hammer and observation nodes must be free to translate")
    force_basis = np.zeros((len(free), 3))
    force_basis[all_to_free[translation[hammer]]] = _I3
    observation = np.zeros(len(free))
    observation[all_to_free[translation[observation_node]]] = _unit_direction(
        settings, "observation_direction",
    )

    surface, surface_fit = _surface_operator(g, equilibrium_positions, translation, free)
    translation_vectors = b_full[:count * 3].reshape(count, 3, -1)
    lever = equilibrium_positions - equilibrium_positions[fixed]
    actuator_force_resultants = translation_vectors.sum(axis=0).T
    actuator_moment_resultants = np.cross(
        lever[:, None, :], translation_vectors.transpose(0, 2, 1),
    ).sum(axis=0)
    rotation_values = q0[count * 3:].reshape(-1, 3)
    summary = {
        "node_count": count,
        "beam_count": len(ordinary_rows),
        "source_beam_count": len(g["beam_ids"]),
        "cable_count": len(g["cable_ids"]),
        "actuator_count": len(actuator_ids),
        "element_count": len(g["beam_ids"]) + len(g["cable_ids"]),
        "full_dofs": n_full, "free_dofs": len(free), "fixed_node_id": fixed + 1,
        "hammer_node_id": hammer + 1, "observation_node_id": observation_node + 1,
        "preload_scale": scale, "replacement": replacement_kind,
        "retained_passive_flexure": with_guide,
        "zero_gravity": True,
        "equilibrium_initial_residual": history[0],
        "equilibrium_residual": history[-1],
        "equilibrium_residual_history": history,
        "equilibrium_max_free_residual": float(np.max(np.abs(residual[free]))),
        "equilibrium_max_free_force_n": float(np.max(np.abs(residual[free[free < count * 3]]))),
        "equilibrium_max_free_moment_nm": float(
            np.max(np.abs(residual[free[free >= count * 3]]), initial=0.)
        ),
        "equilibrium_tolerance": tolerance,
        "reference_displacement_max_m": float(np.max(np.linalg.norm(q0[translation], axis=1))),
        "reference_rotation_max_rad": float(np.max(np.linalg.norm(rotation_values, axis=1))),
        "support_force_n": residual[clamped[:3]].tolist(),
        "support_moment_nm": residual[clamped[3:]].tolist(),
        "cable_tension_range_n": [float(cable_forces.min()), float(cable_forces.max())]
        if cable_forces.size else None,
        "slack_cables": int(np.count_nonzero(cable_forces <= 0)),
        "beam_axial_force_range_n": [float(beam_forces.min()), float(beam_forces.max())]
        if beam_forces.size else None,
        "stiffness_min_scaled_pivot": pivot_k, "mass_min_scaled_pivot": pivot_m,
        "total_mass_kg": float(sum(np.sum(total_mass[translation[:, j], :][:, translation[:, j]])
                                   for j in range(3)) / 3),
        "actuator_ids": list(actuator_ids), "sensor_ids": list(sensor_ids),
        "actuator_parameter_basis": "engineering d31 equivalent with editable material and electrode assumptions",
        "beam_kinematics": "Euler–Bernoulli bending and torsion with small-slope von Kármán axial extension",
        "actuator_kinematics": "coaxial endpoint-distance stroke, prescribed voltage and condensed internal mass",
        "sensor_gauges": [
            {"element_id": value, "node_ids": (g["beam_conn"][row] + 1).tolist(),
             "gauge_length_m": length, "gauge_reference": "biased equilibrium", "axis": axis.tolist()}
            for value, row, length, axis in zip(sensor_ids, sensor_rows, gauge, sensor_axis, strict=True)
        ],
        "actuator_properties": asdict(properties),
        "actuator_ports": [
            {
                "element_id": element_id,
                "node_ids": (rod_conn[i] + 1).tolist(),
                "axis": rod_axis[i].tolist(),
                "stiffness_n_m": cartridge.stiffness,
                "replaced_axial_stiffness_n_m": (
                    g["beam_E"][index] * g["beam_A"][index] / beam_length[index]
                ),
                "free_stroke_m_v": cartridge.free_stroke_per_volt,
                "signed_coupling_n_v": cartridge.coupling,
                "blocked_capacitance_f": cartridge.capacitance,
                "free_capacitance_f": cartridge.free_capacitance,
                "reciprocity_residual_f": (
                    cartridge.free_capacitance - cartridge.capacitance
                    - cartridge.coupling * cartridge.free_stroke_per_volt
                ),
                "mass_kg": cartridge.mass,
                "replaced_host_mass_kg": (
                    g["beam_rho"][index] * g["beam_A"][index] * beam_length[index]
                ),
                "termination_lengths_m": cartridge.lengths.tolist(),
                "bias_voltage_v": float(voltage[i]),
                "archive_preload_n": float(state.rod_preload[i]),
                "equilibrium_axial_force_n": float(rod_forces[i]),
                "force_resultant_n_v": actuator_force_resultants[i].tolist(),
                "moment_resultant_nm_v": actuator_moment_resultants[i].tolist(),
            }
            for i, (element_id, index, cartridge) in enumerate(
                zip(actuator_ids, actuator_rows, cartridges, strict=True)
            )
        ],
    }
    if progress is not None:
        progress("equilibrium", 1., "Clamped working point and mechanical ports are ready")
    return Assembly(
        K=stiffness, M=mass, B=b_full[free], H=h_full[:, free],
        f=force_basis @ _unit_direction(settings, "force_direction"),
        force_basis=force_basis, observation=observation, surface=surface, geometry=g,
        equilibrium=q0[free], coordinates_equilibrium=equilibrium_positions,
        bias_voltage=voltage, capacitance=np.array([c.capacitance for c in cartridges]),
        cable_reference_tension=cable_forces, actuator_ids=actuator_ids, sensor_ids=sensor_ids,
        summary=summary, translational_dofs=all_to_free[translation], _state=state, _free=free,
        _q0=q0, _residual=residual, _rod_extension=rod_extension,
        _sensor_dofs=sensor_dofs, _sensor_difference=sensor_difference,
        _sensor_length=sensor_length, _sensor_gauge=gauge, _surface_fit=surface_fit,
    )
