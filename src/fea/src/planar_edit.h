#ifndef PLANAR_EDIT_H
#define PLANAR_EDIT_H

#include <QList>
#include <QPainterPath>
#include <QString>
#include "planar_region.h"

class Session;

namespace PlanarEdit
{
bool appendSketch(Session &session, uint modelId, const QPainterPath &region, QString *error = nullptr,
                  double targetEdgeLengthM = 0, bool quadratic = false);
bool appendSketch(Session &session, uint modelId, const QPainterPath &region, QString *error,
                  double targetEdgeLengthM, PlanarRegion::ElementFamily family,
                  PlanarRegion::Backend backend = PlanarRegion::Backend::Native,
                  const std::vector<QRectF> &authoredCircleCuts = {});
// Node positions, not physical IDs. A quadratic edge accepts endpoints and its
// midpoint in any click order; native element topology determines their roles.
bool selectMeshTarget(Session &session, uint modelId, const QList<uint> &nodeIds, QString *error = nullptr);
}

#endif
