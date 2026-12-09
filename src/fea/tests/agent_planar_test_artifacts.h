#ifndef AGENT_PLANAR_TEST_ARTIFACTS_H
#define AGENT_PLANAR_TEST_ARTIFACTS_H

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <rnative_result_broker.h>
#include <rml_model.h>

inline bool exportVerifiedPlanarResult(const QDir &output, const QString &name, const QJsonObject &job)
{
    if (!job.value("resultArtifactVerified").toBool()) return false;
    const auto verified = RNativeResultBroker::readVerifiedModels(job.value("resultManifestRef").toString(),
        job.value("resultManifestSha256").toString());
    if (!verified.valid || verified.records.isEmpty() || !verified.records.last().model
        || verified.jobId != job.value("jobId").toString() || verified.artifactId != job.value("resultArtifactId").toString())
        return false;
    // The solver's public RBM may be a relative link into its private run directory.
    const auto path = output.filePath(name);
    verified.records.last().model->write(path, false);
    return QFileInfo(path).size() > 0;
}

#endif
