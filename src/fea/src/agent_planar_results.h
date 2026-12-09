#ifndef AGENT_PLANAR_RESULTS_H
#define AGENT_PLANAR_RESULTS_H

#include <QJsonObject>

class RModel;

namespace AgentPlanarResults
{
//! Read stored planar static fields; a physical node ID additionally measures that same patch across solves.
bool assess(const RModel &solved, QJsonObject &assessment, QString &error, uint nodePhysicalId = 0);

//! Prepare a detached local refinement around a physical surface node.
bool refine(const RModel &solved, const QJsonObject &arguments, RModel &candidate,
            QJsonObject &summary, QString &error);
}

#endif
