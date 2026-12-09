#ifndef CONTROL_MODEL_BRIDGE_H
#define CONTROL_MODEL_BRIDGE_H

#include <QJsonObject>
#include <QString>

class RModel;

namespace AntennaControlModel
{
// The description carries reference data without adding a field to the native file format.
inline constexpr char annotationPrefix[] = "\n\nRange antenna control reference v1: ";
inline constexpr char mechanicsSchema[] = "range.coursework-antenna-mechanics/v1";

struct Binding
{
    QString name;
    QJsonObject geometry;
    QJsonObject mechanics;
    QString fingerprint;
    QString error;

    explicit operator bool() const { return error.isEmpty() && !fingerprint.isEmpty(); }
};

// Compiles the current native FE document. The archived mesh, group roles and
// fixed elbow are required. Native section, material, lumped mass and prestress
// values feed the mechanics snapshot.
Binding bind(const RModel &model);
}

#endif // CONTROL_MODEL_BRIDGE_H
