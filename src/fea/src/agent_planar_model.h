#ifndef AGENT_PLANAR_MODEL_H
#define AGENT_PLANAR_MODEL_H

class QJsonObject;
class QString;
class RModel;

namespace AgentPlanarModel
{
bool validateArguments(const QJsonObject &arguments, QString &error);
// Build a detached model. The caller publishes the candidate after approval.
bool create(const QJsonObject &arguments, RModel &candidate, QJsonObject &summary, QString &error);
}

#endif
