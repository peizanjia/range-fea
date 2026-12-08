#!/usr/bin/env python3
"""Extract the fixed-root reflector example from the archived satellite model.

Requires NumPy, SciPy and h5py for extraction. The exported NPZ only needs
NumPy. The source files are read without changing the satellite checkout.

NPZ coordinates, connectivity and boundary arrays run in source body axes.
Connectivity, front_nodes, fixed_nodes and hammer_node are zero-based node
indices. All *_ids and *_original_rows are one-based; 0 means no source row
or parent for the four added beams. JSON stores one-based physical N/E IDs.
External assembly N1, N2 and N3 are mapped to physical N6646, N6647 and N6648.

SI units: coordinates and gauge lengths in m, point mass in kg, modulus in
Pa, section area in m^2, Iy/Iz/J in m^4, density in kg/m^3, and initial force
in N (tension positive). Front weights are normalized projected areas and
front normals are unit directions in body axes. Source forces are at 1x.
"""

import argparse
import hashlib
import json
import re
from pathlib import Path

import h5py
import numpy as np
from scipy.io import loadmat
from scipy.sparse import csc_matrix, coo_matrix
from scipy.sparse.csgraph import connected_components


REPO = Path(__file__).resolve().parents[2]
REFERENCE = "data/generated/leo_thermal/antenna_reference.mat"
FORMFINDING = "antenna_formfinding.mat"
IMPACT = "results/leo_impact_study/model_views/impact_geometry.json"
REBUILD_CONFIG = "config/leo_coupled_rebuild_config.m"
MATERIALS = "src/leo/thermal/leo_material_library.m"
GROUP_SETS = ("trussElements", "frontNetElements", "rearNetElements", "tieElements")
GROUP_COUNTS = (900, 2718, 2718, 980)
GROUP_NAMES = ("antenna_truss_beam", "front_net_cable", "rear_net_cable", "tie_cable")
BEAM_PROPERTIES = ("E", "G", "A", "Iy", "Iz", "J", "rho")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def hash_file(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def vector(source, key, dtype=float):
    return np.asarray(source[key][...], dtype=dtype).ravel()


def mat_text(dataset):
    return "".join(map(chr, dataset[...].ravel()))


def small_arm_properties(source, nominal):
    # The impact archive is built with the coupled-rebuild material override.
    config = (source / REBUILD_CONFIG).read_text(encoding="utf-8")
    require(re.search(r"cfg\.leo\.defaults\.materialName\s*=\s*'aluminium6061T6'", config),
            "The impact model no longer selects aluminium 6061-T6")
    library = (source / MATERIALS).read_text(encoding="utf-8")
    aluminium = re.search(r"\bal\s*=\s*struct\('name','Aluminium 6061-T6',(.*?)\);", library, re.S)
    require(aluminium, "Cannot locate the impact model aluminium material")
    props = {key: float(value) for key, value in re.findall(
        r"'(E|nu|rho)'\s*,\s*([+.\deE-]+)", aluminium[1])}
    require(set(props) == {"E", "nu", "rho"}, "Incomplete aluminium material data")
    props["G"] = props["E"] / (2 * (1 + props.pop("nu")))
    outer = float(vector(nominal, "smallDiameter")[0]) / 2
    inner = outer - float(vector(nominal, "wallThickness")[0])
    require(0 < inner < outer, "Small-arm tube radii are invalid")
    props["A"] = np.pi * (outer**2 - inner**2)
    props["Iy"] = props["Iz"] = np.pi * (outer**4 - inner**4) / 4
    props["J"] = 2 * props["Iy"]
    return props


def extract(source):
    frozen = loadmat(source / FORMFINDING, simplify_cells=True)["cacheRecord"]["antenna"]
    impact = json.loads((source / IMPACT).read_text(encoding="utf-8"))
    drawing = impact["geometry"]
    source_hashes = {path: hash_file(source / path) for path in
                     (REFERENCE, FORMFINDING, IMPACT, REBUILD_CONFIG, MATERIALS)}

    with h5py.File(source / REFERENCE) as archive:
        table = archive["a/mesh/elements"]
        coords = archive["a/mesh/nodes"][...].T
        conn = table["conn"][...].T.astype(int) - 1
        groups = np.array([mat_text(archive[ref]) for ref in table["group"][...].ravel()])
        original_rows = vector(table, "originalAntennaRow", int)
        parents = vector(table, "parentage", int)
        force = vector(table, "initialForce")
        is_beam = vector(table, "type", int) == 1
        masses = vector(archive["a/mesh"], "pointMass")

        require(mat_text(archive["a/provenance/frozenOriginalHash"]) == source_hashes[FORMFINDING],
                "The archived FE reference was assembled from another form-finding cache")
        np.testing.assert_array_equal(coords, frozen["nodes"])
        np.testing.assert_array_equal(coords, drawing["antennaNodes"])
        require(len(coords) == 6645, "Unexpected antenna node count")
        expected_rows = np.concatenate([frozen["sets"][key] for key in GROUP_SETS])
        np.testing.assert_array_equal(original_rows, expected_rows)
        np.testing.assert_array_equal(conn + 1, frozen["elements"][original_rows - 1])
        np.testing.assert_array_equal(conn + 1, impact["antennaConnectivity"])
        np.testing.assert_array_equal(vector(table, "type", int), impact["antennaElementType"])
        np.testing.assert_array_equal(parents, frozen["elementParentage"][original_rows - 1])
        np.testing.assert_array_equal(groups, np.repeat(GROUP_NAMES, GROUP_COUNTS))
        np.testing.assert_array_equal(force[~is_beam], frozen["elementInitialForce"][original_rows[~is_beam] - 1])
        require(np.all(force[~is_beam] > 0), "The exported cable preload must be tensile")

        # The frozen full FE mass provides an independent rigid-translation check.
        source_mass = archive["a/M"]
        translation_basis = archive["a/R6"][:3, :].T
        mass_matrix = csc_matrix((source_mass["data"][...], source_mass["ir"][...], source_mass["jc"][...]))
        antenna_lengths = np.linalg.norm(coords[conn[:, 1]] - coords[conn[:, 0]], axis=1)
        antenna_mass = masses.sum() + (antenna_lengths * vector(table, "A") * vector(table, "rho")).sum()
        np.testing.assert_allclose(translation_basis.T @ (mass_matrix @ translation_basis),
                                   antenna_mass * np.eye(3), rtol=1e-12, atol=1e-12)

        # Keep the source projected-area quadrature on the original front knots.
        front_nodes = vector(archive["a/outputs"], "nodeIds", int) - 1
        weights = vector(archive["a/outputs"], "areaWeights")
        expected_front = np.isin(frozen["sets"]["frontNetNodes"], frozen["formFinding"]["freeNodeIds"])
        np.testing.assert_array_equal(front_nodes + 1, frozen["sets"]["frontNetNodes"][expected_front])
        np.testing.assert_allclose(weights @ coords[front_nodes], vector(archive["a/outputs"], "center"), atol=1e-13)
        require(len(weights) == 121 and np.all(weights > 0) and abs(weights.sum() - 1) < 1e-12,
                "Invalid front-net quadrature")
        focal_length = vector(archive["cfg/antenna"], "focalLength")[0]
        normals = np.column_stack((coords[front_nodes, :2] / (2 * focal_length), np.ones(len(front_nodes))))
        normals /= np.linalg.norm(normals, axis=1)[:, None]

        interface = archive["cfg/fem/interface"]
        fork = {key: vector(interface, "area" if key == "A" else key)[0] for key in BEAM_PROPERTIES}
        small_arm = small_arm_properties(source, archive["cfg/leo/defaults"])
        beam_properties = {f"beam_{key}": np.r_[vector(table, key)[is_beam],
                                                np.repeat([fork[key], small_arm[key]], 2)]
                           for key in BEAM_PROPERTIES}
        cable_properties = {f"cable_{key}": vector(table, key)[~is_beam] for key in ("E", "A", "rho")}

    antenna_count = len(coords)
    interface_nodes = np.asarray(impact["antennaInterfaceNodeIds"])
    np.testing.assert_array_equal(interface_nodes, frozen["interfaceNodes"])
    np.testing.assert_array_equal(interface_nodes, [1, 19])
    external_groups = ("antenna_yoke", "boom_small")
    external_rows = [i for group in external_groups for i, value in enumerate(drawing["beamGroups"])
                     if value == group]
    external_conn = np.asarray(drawing["beamConnectivity"])[external_rows]
    np.testing.assert_array_equal(external_conn, [[-1, 1], [-2, 1], [1, 2], [2, 3]])
    node_map = {-2: int(interface_nodes[1]), -1: int(interface_nodes[0]),
                1: antenna_count + 1, 2: antenna_count + 2, 3: antenna_count + 3}
    external_conn = np.array([[node_map[start] - 1, node_map[end] - 1] for start, end in external_conn])
    external_coords = np.asarray(drawing["nodes"])[:3]
    np.testing.assert_array_equal(external_coords[2], drawing["elbow"])
    np.testing.assert_array_equal(external_coords[2], [6.225, 0.0, -2.0])
    coords = np.vstack((coords, external_coords))
    points = {point["Point"]: point for point in impact["points"]}
    hammer_node, fixed_node = points["Antenna"]["NodeID"] - 1, coords.shape[0] - 1
    require(hammer_node == 4 and points["Elbow"]["NodeID"] == 3, "Archive impact IDs changed")
    np.testing.assert_allclose(coords[hammer_node], [points["Antenna"][key] for key in ("X_m", "Y_m", "Z_m")],
                               rtol=0, atol=1e-14)

    # Archive E IDs index its grouped FE table. Preserve its explicit mapping
    # to the separate form-finding rows and original physical mother members.
    element_ids = np.arange(1, len(conn) + 1)
    candidates = {}
    for parent in np.unique(parents[is_beam]):
        rows = np.flatnonzero(is_beam & (parents == parent))
        lengths = antenna_lengths[rows]
        distances = abs(np.cumsum(lengths) - (lengths + lengths.sum()) / 2)
        # Both central children of an even subdivision can have the same
        # midpoint distance. Resolve numerical ties by source row order.
        candidates[parent] = rows[np.flatnonzero(distances <= distances.min() + 1e-12)[0]]
    for member in impact["controlMembers"]:
        row = candidates[member["parentId"]]
        require(element_ids[row] == member["element"], "Archived candidate ID changed")
        np.testing.assert_array_equal(conn[row] + 1, member["nodeIds"])
    selected = np.array(list(candidates.values()))
    require(len(selected) == 72 and np.all(antenna_lengths[selected] > 0.06),
            "Unexpected candidate count or insufficient length for the 60 mm stack")
    beam_ids = np.r_[element_ids[is_beam], np.arange(len(conn) + 1, len(conn) + 5)]
    cable_ids = element_ids[~is_beam]
    beam_conn = np.vstack((conn[is_beam], external_conn))
    cable_conn = conn[~is_beam]
    beam_groups = np.r_[groups[is_beam], np.repeat(external_groups, 2)]
    cable_groups = groups[~is_beam]
    data = dict(coords=coords, beam_conn=beam_conn, cable_conn=cable_conn,
                beam_ids=beam_ids, cable_ids=cable_ids, beam_groups=beam_groups, cable_groups=cable_groups,
                beam_parent_ids=np.r_[parents[is_beam], np.zeros(4, dtype=int)], cable_parent_ids=parents[~is_beam],
                beam_original_rows=np.r_[original_rows[is_beam], np.zeros(4, dtype=int)],
                cable_original_rows=original_rows[~is_beam], external_beam_source_ids=np.asarray(external_rows) + 1,
                beam_N0=np.r_[force[is_beam], np.zeros(4)], cable_T0=force[~is_beam],
                point_mass=np.r_[masses, np.zeros(3)], fixed_nodes=np.array([fixed_node]),
                hammer_node=np.array(hammer_node), hammer_direction=np.array([0.0, 0.0, 1.0]),
                front_nodes=front_nodes, front_weights=weights, front_normals=normals,
                selectable_beam_ids=element_ids[selected], gauge_beam_ids=element_ids[selected],
                gauge_lengths=antenna_lengths[selected], **beam_properties, **cable_properties)
    geometry = dict(schema="range.coursework-antenna-geometry/v1", units="m", nodes=coords.tolist(),
                    coordinate_system=impact["coordinateSystem"],
                    beams=line_rows(beam_ids, beam_conn, beam_groups),
                    cables=line_rows(cable_ids, cable_conn, cable_groups),
                    selectable_beam_ids=element_ids[selected].tolist(), hammer_node_id=hammer_node + 1,
                    fixed_node_id=fixed_node + 1, external_node_ids=list(range(antenna_count + 1, fixed_node + 2)),
                    gauge_lengths_m=dict(zip(element_ids[selected].tolist(), antenna_lengths[selected].tolist())),
                    archived_control_members=impact["controlMembers"])
    audit = validate(data)
    audit.update(antenna_mass_kg=antenna_mass, source_sha256=source_hashes,
                 prestress_description="Signed 1x source forces. The archived ring-frame axial balance is approximate.",
                 antenna_element_ids="One-based row in archived grouped FE table. *_original_rows maps to form-finding.",
                 external_connections=geometry["beams"][-4:], fixed_xyz_m=coords[fixed_node].tolist(),
                 hammer_xyz_m=coords[hammer_node].tolist(), archived_control_members=impact["controlMembers"])
    return data, geometry, audit


def line_rows(ids, conn, groups):
    return [[i, n1, n2, group] for i, (n1, n2), group in zip(ids.tolist(), (conn + 1).tolist(), groups.tolist())]


def validate(data):
    coords, beams, cables = (data[key] for key in ("coords", "beam_conn", "cable_conn"))
    fixed = data["fixed_nodes"][0]
    require(coords.shape == (6648, 3) and beams.shape == (904, 2) and cables.shape == (6416, 2),
            "Unexpected crop size")
    require(all(np.isfinite(values).all() for values in data.values() if values.dtype.kind != "U"),
            "Nonfinite values in the FE input")
    conn = np.vstack((beams, cables))
    require(conn.min() == 0 and conn.max() == len(coords) - 1, "Connectivity indices out of bounds")
    component_graph = coo_matrix((np.ones(len(conn)), conn.T), shape=(len(coords), len(coords)))
    require(connected_components(component_graph, directed=False, return_labels=False) == 1,
            "After cropping, the structure must remain connected to the clamp")
    direction = coords[conn[:, 1]] - coords[conn[:, 0]]
    lengths = np.linalg.norm(direction, axis=1)
    require(np.all(lengths > 0), "Zero-length elements")
    require(np.all(data["point_mass"] >= 0), "Negative point mass")
    for key in (*[f"beam_{key}" for key in BEAM_PROPERTIES], "cable_E", "cable_A", "cable_rho"):
        require(np.all(data[key] > 0), f"Nonpositive {key}")
    ids = np.r_[data["beam_ids"], data["cable_ids"]]
    np.testing.assert_array_equal(np.sort(ids), np.arange(1, len(conn) + 1))
    dofs = 3 * len(coords) + 3 * len(np.unique(beams))
    require(dofs == 22545 and fixed in beams, "Unexpected number of beam DOFs or clamp off the beam network")
    axial = direction * (np.r_[data["beam_N0"], data["cable_T0"]] / lengths)[:, None]
    nodal = np.zeros_like(coords)
    np.add.at(nodal, conn[:, 0], -axial)
    np.add.at(nodal, conn[:, 1], axial)
    np.testing.assert_allclose(data["front_weights"].sum(), 1, atol=1e-12)
    np.testing.assert_allclose(np.linalg.norm(data["front_normals"], axis=1), 1, atol=1e-12)
    mass = data["point_mass"].sum() + lengths @ np.r_[data["beam_rho"] * data["beam_A"],
                                                       data["cable_rho"] * data["cable_A"]]
    return dict(nodes=len(coords), beams=len(beams), cables=len(cables), free_dofs=dofs - 6, components=1,
                point_mass_kg=float(data["point_mass"].sum()), total_mass_kg=float(mass),
                cable_pretension_range_n=[float(data["cable_T0"].min()), float(data["cable_T0"].max())],
                beam_axial_force_range_n=[float(data["beam_N0"].min()), float(data["beam_N0"].max())],
                free_nodal_axial_residual_norm_n=float(np.linalg.norm(np.delete(nodal, fixed, axis=0))),
                front_knots=len(data["front_nodes"]), selectable_ring_members=len(data["selectable_beam_ids"]))


def write_json(path, data, compact=False):
    options = {"separators": (",", ":")} if compact else {"indent": 2}
    path.write_text(json.dumps(data, allow_nan=False, **options) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="satellite-vibration-control checkout")
    parser.add_argument("--output-dir", type=Path, default=REPO / "src/fea/examples/antenna-control")
    parser.add_argument("--audit", type=Path, help="optional validation JSON in this checkout")
    args = parser.parse_args()
    output_dir = args.output_dir.resolve()
    require(output_dir.is_relative_to(REPO), "Output must be inside the Range FEA checkout")
    if args.audit:
        require(args.audit.resolve().is_relative_to(REPO), "Audit must be inside the Range FEA checkout")

    data, geometry, audit = extract(args.source)
    output_dir.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(output_dir / "antenna.npz", **data)
    write_json(output_dir / "geometry.json", geometry, compact=True)
    if args.audit:
        args.audit.parent.mkdir(parents=True, exist_ok=True)
        write_json(args.audit, audit)
    print(f"Exported {audit['nodes']} nodes, {audit['beams']} beams, {audit['cables']} cables, "
          f"and {audit['selectable_ring_members']} actuator and strain-gauge positions.")


if __name__ == "__main__":
    main()
