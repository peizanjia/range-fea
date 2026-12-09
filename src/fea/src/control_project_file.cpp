#include "control_project_file.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

namespace
{
const QString format = QStringLiteral("range.control-project/v1");
// Version 1 carries both base64 strings and their decoded copies in memory.
constexpr qint64 assetLimit = 64 * 1024 * 1024;
constexpr qint64 projectLimit = 192 * 1024 * 1024;

QString tr(const char *s) { return QCoreApplication::translate("ControlProjectFile", s); }

bool readBytes(const QString &path, QByteArray &bytes, QString &error, qint64 limit = assetLimit)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.size() <= 0 || info.size() > limit)
    {
        error = tr("%1 must be a nonempty regular file no larger than %2 MiB.").arg(path).arg(limit / (1024 * 1024));
        return false;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly))
    {
        bytes = file.read(info.size());
        if (file.error() == QFileDevice::NoError && bytes.size() == info.size() && file.atEnd()) return true;
    }
    error = tr("Could not read %1.").arg(path);
    return false;
}

bool writeBytes(const QString &path, const QByteArray &bytes, QString &error)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit()) return true;
    error = tr("Could not save %1.").arg(path);
    return false;
}

QString digest(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QJsonObject asset(const QByteArray &bytes)
{
    return {{"sha256", digest(bytes)}, {"base64", QString::fromLatin1(bytes.toBase64())}};
}

bool extract(const QJsonValue &value, const QString &path, QString &error)
{
    const auto object = value.toObject();
    const auto encoded = object.value("base64").toString();
    if (encoded.size() > 4 * ((assetLimit + 2) / 3))
    {
        error = tr("The embedded file exceeds the control project asset size limit.");
        return false;
    }
    const auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(),
                                                         QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.isEmpty() || decoded.decoded.size() > assetLimit
        || object.value("sha256").toString() != digest(decoded.decoded))
    {
        error = tr("The embedded %1 is missing or damaged.").arg(QFileInfo(path).fileName());
        return false;
    }
    return writeBytes(path, decoded.decoded, error);
}
}

bool ControlProjectFile::save(const QString &path, const QString &nativeModelPath,
                              QJsonObject configuration, const QJsonObject &scope, QString &error)
{
    QByteArray model;
    if (!readBytes(nativeModelPath, model, error)) return false;
    QJsonObject project{{"format", format}, {"nativeModel", asset(model)}, {"scope", scope}};
    auto load = configuration.value("excitation").toObject();
    if (load.value("kind") == QJsonValue("csv"))
    {
        QByteArray history;
        if (!readBytes(load.value("file").toString(), history, error)) return false;
        project.insert("forceHistory", asset(history));
    }
    load.remove("file");
    configuration.insert("excitation", load);
    project.insert("configuration", configuration);
    return writeBytes(path, QJsonDocument(project).toJson(QJsonDocument::Compact), error);
}

bool ControlProjectFile::unpack(const QString &path, const QDir &directory, QJsonObject &configuration,
                                QJsonObject &scope, QString &error)
{
    QByteArray bytes;
    if (!readBytes(path, bytes, error, projectLimit)) return false;
    const auto project = QJsonDocument::fromJson(bytes).object();
    if (project.value("format") != QJsonValue(format) || !project.value("configuration").isObject())
    {
        error = tr("This file does not contain a supported Range control project.");
        return false;
    }
    if (!extract(project.value("nativeModel"), directory.filePath("model.rbm"), error)) return false;
    configuration = project.value("configuration").toObject();
    auto load = configuration.value("excitation").toObject();
    load.remove("file");
    if (load.value("kind") == QJsonValue("csv"))
    {
        if (!extract(project.value("forceHistory"), directory.filePath("excitation.csv"), error)) return false;
        load.insert("file", "excitation.csv");
    }
    configuration.insert("excitation", load);
    scope = project.value("scope").toObject();
    return true;
}
