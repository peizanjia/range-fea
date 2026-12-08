#ifndef PLANAR_GMSH_H
#define PLANAR_GMSH_H

#include <QPointF>
#include <QRectF>
#include <QString>
#include <array>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace PlanarGmsh
{
struct Segment { QPointF a, b; std::size_t contour; bool curveDerived; };
struct Mesh
{
    std::vector<QPointF> nodes;
    std::vector<std::array<uint,3>> triangles;
    std::map<std::pair<uint,uint>,std::size_t> boundarySegments;
    std::map<std::pair<uint,uint>,QPointF> midsides;
    std::map<std::size_t,QRectF> circles;
};

bool available();
bool generate(const std::vector<Segment> &segments, const std::vector<QRectF> &authoredCircles,
              double spacing, bool quadratic, Mesh &mesh, QString *error);
}
#endif
