#ifndef CONTROL_PROJECT_FILE_H
#define CONTROL_PROJECT_FILE_H

#include <QDir>
#include <QJsonObject>

namespace ControlProjectFile
{
    bool save(const QString &path, const QString &nativeModelPath, QJsonObject configuration,
              const QJsonObject &scope, QString &error);
    // Extract into a new private directory. File names in the container are never used as paths.
    bool unpack(const QString &path, const QDir &directory, QJsonObject &configuration,
                QJsonObject &scope, QString &error);
}

#endif
