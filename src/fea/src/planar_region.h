#ifndef PLANAR_REGION_H
#define PLANAR_REGION_H

#include <QPainterPath>
#include <QString>
#include <vector>

class RModel;

namespace PlanarRegion
{
enum class ElementFamily { Tri1, Tri2, Quad1 };
enum class Backend { Native, Gmsh };
// Scale-aware Boolean operations preserve small curved contours in SI units.
// Each contour is resolved at 1024 Qt units, up to a total extent of 1e8 units.
QPainterPath unite(const QPainterPath &left, const QPainterPath &right);
QPainterPath intersect(const QPainterPath &left, const QPainterPath &right);
QPainterPath subtract(const QPainterPath &left, const QPainterPath &right);

// Append an XY mesh with separately selectable faces, boundary edges and vertices.
// Curves are flattened at 1/1024 of the smallest contour extent, capped at 1e8
// Qt units across the full region. Existing entities are
// preserved, and any rejected input leaves model unchanged. New faces use plane
// stress and 0.001 m thickness with only UZ restrained to zero; boundary
// lines/points have zero section/volume.
// Conforming Delaunay refinement recovers every boundary chord, refines poor
// triangles toward a 20 degree minimum angle, and rejects unsafe/nonconvergent
// meshes rather than publishing missing boundaries or sliver-filled regions.
// Smooth closed contours (all turns below 15 degrees) form one boundary group.
// A zero target selects extent/25; positive targets are expressed in metres.
// Quadratic order shares one midside node per edge across TRI2 and TRUSS2.
bool append(RModel &model, const QPainterPath &region, QString *error = nullptr,
            double targetEdgeLengthM = 0, bool quadratic = false);
// QUAD1 splits each conforming triangle into three convex bilinear quads,
// sharing edge midpoints and splitting boundary lines. This is an unstructured
// all-quad subdivision, not a mapped or recombined mesh.
bool append(RModel &model, const QPainterPath &region, QString *error,
            double targetEdgeLengthM, ElementFamily family, Backend backend = Backend::Native,
            const std::vector<QRectF> &authoredCircleCuts = {});
}

#endif
