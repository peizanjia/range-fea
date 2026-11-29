#include "convergence_graph_object.h"

#include <QFile>
#include <QRegularExpression>
#include <QTextStream>

#include <cmath>

namespace
{
QStringList splitRecord(const QString &line)
{
    static const QRegularExpression delimiter(QStringLiteral("[|;]"));
    return line.split(delimiter);
}
}

ConvergenceGraphObject::ConvergenceGraphObject(const QString &fileName) :
    sourceFileName(fileName)
{
}

bool ConvergenceGraphObject::refresh()
{
    QFile file(sourceFileName);
    QByteArray contents;
    QString error;
    if (file.open(QIODevice::ReadOnly))
    {
        contents = file.readAll();
        if (file.error() != QFileDevice::NoError)
        {
            error = file.errorString();
            contents.clear();
        }
    }
    else
    {
        error = file.errorString();
    }

    if (contents == sourceContents && error == readError)
        return false;

    sourceContents = contents;
    readError = error;
    sourceIterationLabel.clear();
    dataColumns.clear();
    if (!sourceContents.isEmpty())
    {
        QTextStream stream(sourceContents);
        QStringList header = splitRecord(stream.readLine());
        sourceIterationLabel = header.takeFirst().trimmed().left(256);
        for (const QString &label : header)
            dataColumns.append(label.trimmed().left(256));
    }
    return true;
}

QVector<ConvergenceGraphObject::Sample> ConvergenceGraphObject::readSamples(int column, qsizetype &malformedRows) const
{
    malformedRows = 0;
    QVector<Sample> samples;
    if (column < 0 || column >= dataColumns.size())
        return samples;

    const int valueColumn = column + 1;
    QTextStream stream(sourceContents);
    stream.readLine(); // Header.
    for (quint64 ordinal = 0; !stream.atEnd(); ++ordinal)
    {
        const QStringList fields = splitRecord(stream.readLine());
        bool iterationOk = false;
        bool valueOk = false;
        const uint iteration = fields.value(0).toUInt(&iterationOk);
        const double value = fields.value(valueColumn).toDouble(&valueOk);
        if (!iterationOk || !valueOk || !std::isfinite(value))
        {
            ++malformedRows;
            continue;
        }
        samples.append(Sample{iteration, value, ordinal});
    }
    return samples;
}
