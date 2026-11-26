#!/usr/bin/env python3
"""Verify goal-oriented TRI3 refinement on a manufactured linear-elastic plane-strain problem."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path

import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.linalg import spsolve
from scipy.integrate import quad

MU = 1.0
LAMBDA = 1.5
CONSTITUTIVE = np.array([
    [LAMBDA + 2*MU, LAMBDA, 0],
    [LAMBDA, LAMBDA + 2*MU, 0],
    [0, 0, MU],
])
CENTERS = (0.25, 0.75)
WIDTH = 0.065


@dataclass(frozen=True)
class Mesh:
    nodes: np.ndarray
    cells: np.ndarray


def square_mesh(divisions):
    grid = np.linspace(0, 1, divisions + 1)
    nodes = np.column_stack([array.ravel() for array in np.meshgrid(grid, grid)])
    cells = []
    for j in range(divisions):
        for i in range(divisions):
            a = j*(divisions + 1) + i
            b, c = a + 1, a + divisions + 1
            cells.extend(((a, b, c + 1), (a, c + 1, c)))
    return Mesh(nodes, np.array(cells))


def refine(mesh, marked):
    """Split all marked edges and close adjacent cells without hanging nodes."""
    edges = {}
    nodes = list(mesh.nodes)
    parents = []
    for index in marked:
        a, b, c = mesh.cells[index]
        for left, right in ((a, b), (b, c), (c, a)):
            edge = tuple(sorted((left, right)))
            if edge not in edges:
                edges[edge] = len(nodes)
                nodes.append((mesh.nodes[left] + mesh.nodes[right])/2)
                parents.append(edge)
    cells, owners = [], []
    for index, cell in enumerate(mesh.cells):
        a, b, c = cell
        vertices = [a, b, c]
        mids = [edges.get(tuple(sorted(edge))) for edge in ((a, b), (b, c), (c, a))]
        count = sum(mid is not None for mid in mids)
        if count == 0:
            children = [tuple(cell)]
        elif count == 3:
            ab, bc, ca = mids
            children = [(a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)]
        else:
            # Rotate so the first edge is the sole split, or the sole unsplit edge.
            pivot = next(i for i, mid in enumerate(mids) if (mid is not None) == (count == 1))
            a, b, c = vertices[pivot:] + vertices[:pivot]
            ab, bc, ca = mids[pivot:] + mids[:pivot]
            if count == 1:
                children = [(a, ab, c), (ab, b, c)]
            else:
                children = [(c, ca, bc), (a, b, bc), (a, bc, ca)]
        cells.extend(children)
        owners.extend([index]*len(children))
    return Mesh(np.array(nodes), np.array(cells)), np.array(owners), np.array(parents, dtype=int)


def gaussian(x, center):
    return np.exp(-((x-center)/WIDTH)**2)


def field_shape(x, center, derivative=0):
    taper = x*(1-x)
    first = 1-2*x
    slope = -2*(x-center)/WIDTH**2
    base = gaussian(x, center)/(center*(1-center))
    if derivative == 1:
        return base*(first+taper*slope)
    if derivative == 2:
        return base*(-2+2*first*slope+taper*(slope*slope-2/WIDTH**2))
    return base*taper


def integral(function):
    return quad(function,0,1,epsabs=1e-14,epsrel=1e-13)[0]


X_NORMALIZATION = tuple(integral(lambda x: gaussian(x,c)) for c in CENTERS)
Y_NORMALIZATION = integral(lambda y: gaussian(y,.5))


def problem_data(x, y):
    p = [sum(field_shape(x,c,d) for c in CENTERS) for d in range(3)]
    q = [field_shape(y,.5,d) for d in range(3)]
    # u = (p(x) q(y), 0), f = -div(C epsilon(u)).
    force = np.stack((-(LAMBDA+2*MU)*p[2]*q[0] - MU*p[0]*q[2],
                      -(LAMBDA+MU)*p[1]*q[1]), axis=-1)
    goals = [gaussian(x,c)*gaussian(y,.5)/(norm*Y_NORMALIZATION)
             for c,norm in zip(CENTERS,X_NORMALIZATION)]
    return force, np.column_stack(goals)


def exact_goals():
    # Independent separable quadrature of the manufactured displacement.
    y_average = integral(lambda y: field_shape(y,.5)*gaussian(y,.5))/Y_NORMALIZATION
    return np.array([y_average*integral(lambda x: sum(field_shape(x,c) for c in CENTERS)
                                       *gaussian(x,goal))/norm
                     for goal,norm in zip(CENTERS,X_NORMALIZATION)])


def element_forms(mesh):
    vertices = mesh.nodes[mesh.cells]
    ax, bx, cx = vertices[:,:,0].T
    ay, by, cy = vertices[:,:,1].T
    jac = (bx-ax)*(cy-ay) - (cx-ax)*(by-ay)
    if np.any(jac <= 0):
        raise ValueError("Mesh must contain positive, nondegenerate triangles")
    dx = np.column_stack((by-cy, cy-ay, ay-by))/jac[:,None]
    dy = np.column_stack((cx-bx, ax-cx, bx-ax))/jac[:,None]
    strain = np.zeros((len(jac), 3, 6))
    strain[:,0,::2], strain[:,1,1::2] = dx, dy
    strain[:,2,::2], strain[:,2,1::2] = dy, dx
    stiffness = jac[:,None,None]/2*np.einsum('eai,ab,ebj->eij',strain,CONSTITUTIVE,strain)
    force = np.zeros((len(jac),3,2))
    goals = np.zeros((len(jac),3,2))
    points, weights = np.polynomial.legendre.leggauss(12)
    for r, wr in zip((points+1)/2, weights/2):
        for s, ws in zip((points+1)/2, weights/2):
            # Duffy map from square quadrature to triangle barycentric coordinates.
            shape = np.array([(1-r)*(1-s), r, (1-r)*s])
            x, y = np.einsum('n,eni->ei', shape, vertices).T
            f, g = problem_data(x, y)
            weight = jac*wr*ws*(1-r)
            force += weight[:,None,None]*shape[None,:,None]*f[:,None,:]
            goals += weight[:,None,None]*shape[None,:,None]*g[:,None,:]
    goal_load = np.zeros((len(jac),6,2))
    goal_load[:,::2] = goals
    dofs = (2*mesh.cells[:,:,None] + np.arange(2)).reshape(-1,6)
    return stiffness, force.reshape(-1,6), goal_load, dofs


def solve(mesh, forms):
    stiffness, force, goals, dofs = forms
    size = 2*len(mesh.nodes)
    matrix = coo_matrix((stiffness.ravel(), (np.repeat(dofs,6,axis=1).ravel(),
                                            np.tile(dofs,(1,6)).ravel())), shape=(size,size)).tocsr()
    rhs = np.zeros((size,3))
    np.add.at(rhs, dofs, np.concatenate((force[:,:,None],goals),axis=2))
    boundary = np.any((mesh.nodes == 0) | (mesh.nodes == 1), axis=1)
    free = np.flatnonzero(np.repeat(~boundary,2))
    values = np.zeros_like(rhs)
    reduced = matrix[free][:,free]
    values[free] = spsolve(reduced,rhs[free])
    residual = reduced@values[free] - rhs[free]
    relative = np.linalg.norm(residual,axis=0)/np.linalg.norm(rhs[free],axis=0)
    return values, rhs[:,1:].T@values[:,0], len(free), relative


def estimate(mesh, solution):
    enriched, owner, parents = refine(mesh, range(len(mesh.cells)))
    forms = element_forms(enriched)
    fine, fine_goals, _, _ = solve(enriched, forms)
    cols = solution.reshape(-1,2,3)
    interpolation = np.concatenate((cols, cols[parents].mean(axis=1)),axis=0).reshape(-1,3)
    stiffness, force, _, dofs = forms
    residual = force - np.einsum('eij,ej->ei',stiffness,interpolation[dofs,0])
    dual = fine[dofs,1:] - interpolation[dofs,1:]
    local = np.zeros((len(mesh.cells),2))
    np.add.at(local, owner, np.einsum('ei,eig->eg', residual, dual))
    return local, fine_goals


def mark(indicator, fraction):
    if not 0 < fraction <= 1 or not np.isfinite(indicator).all():
        raise ValueError("Bulk marking requires finite indicators and a fraction in (0, 1]")
    # Bulk chasing on absolute signed-goal contributions avoids cancellation.
    magnitude = np.abs(indicator)
    order = np.argsort(-magnitude, kind='stable')
    cumulative = np.cumsum(magnitude[order])
    if not len(cumulative) or cumulative[-1] == 0:
        return order[:0]
    stop = np.searchsorted(cumulative, fraction*cumulative[-1])+1
    return order[:stop]


def level(mesh, exact):
    solution, goals, count, residual = solve(mesh, element_forms(mesh))
    out = {'cells':len(mesh.cells), 'free_dofs':count, 'goals':goals.tolist(),
           'absolute_goal_error':np.abs(exact-goals).tolist(), 'relative_residual':residual.tolist()}
    return solution, goals, out


def validate_mesh(mesh):
    a, b, c = mesh.nodes[mesh.cells].transpose(1,0,2)
    ab, ac = b-a, c-a
    area = (ab[:,0]*ac[:,1] - ab[:,1]*ac[:,0])/2
    if np.any(area <= 0) or not np.isclose(area.sum(),1,rtol=0,atol=1e-12):
        raise ValueError("Refinement violated orientation or domain area")
    edges = np.concatenate((mesh.cells[:,[0,1]],mesh.cells[:,[1,2]],mesh.cells[:,[2,0]]))
    edges, counts = np.unique(np.sort(edges,axis=1),axis=0,return_counts=True)
    vertices = mesh.nodes[edges]
    on_boundary = np.any(np.all(vertices == 0,axis=1) | np.all(vertices == 1,axis=1),axis=1)
    if np.any(counts != np.where(on_boundary,1,2)):
        raise ValueError("Refinement created a hanging edge or invalid edge incidence")


def benchmark():
    exact = exact_goals()
    base = square_mesh(8)
    uniform = []
    for divisions in (8, 16, 24, 32, 48, 64):
        _, _, row = level(square_mesh(divisions), exact)
        uniform.append(row)
    histories = []
    for goal in range(2):
        mesh, history = base, []
        for iteration in range(7):
            validate_mesh(mesh)
            solution, goals, row = level(mesh, exact)
            indicators, enriched_goals = estimate(mesh, solution)
            signed = indicators.sum(axis=0)
            effectivity = signed/(exact-goals)
            row.update(signed_estimate=signed.tolist(), effectivity=effectivity.tolist(),
                       enriched_difference=(enriched_goals-goals).tolist())
            if not np.allclose(signed,enriched_goals-goals,rtol=3e-7,atol=2e-10):
                raise ValueError("Local residual sum disagrees with nested goal difference")
            history.append(row)
            if iteration < 6:
                marked = mark(indicators[:,goal], .55)
                row['marked_cells'] = len(marked)
                row['marked_centroid_x'] = float(mesh.nodes[mesh.cells[marked],0].mean())
                mesh, _, _ = refine(mesh, marked)
        histories.append(history)
    return {'scope':'manufactured linear plane strain, unit square, independent TRI3 solver',
            'field_width':WIDTH, 'centers_x':list(CENTERS),
            'exact_goals':exact.tolist(),
            'bulk_fraction':.55, 'uniform':uniform, 'goal_left':histories[0], 'goal_right':histories[1]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.write_text(json.dumps(benchmark(),indent=2,allow_nan=False)+'\n')


if __name__ == '__main__':
    main()
