#ifndef STATIC_CONTINUATION_RUN_H
#define STATIC_CONTINUATION_RUN_H

#include <QString>

#include <optional>

void runStaticContinuation(const QString &modelPath, const QString &outputDirectory,
                           std::optional<uint> stopAfter, std::optional<uint> correctionLimit, bool resume,
                           const std::optional<QString> &expectedRunId);

#endif
