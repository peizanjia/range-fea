#ifndef CONVERGENCE_GRAPH_OBJECT_H
#define CONVERGENCE_GRAPH_OBJECT_H

#include <QByteArray>
#include <QStringList>
#include <QVector>

//! Read-only snapshot of a solver convergence log.
class ConvergenceGraphObject
{
public:
    struct Sample
    {
        uint iteration;
        double value;
        quint64 ordinal;
    };

    explicit ConvergenceGraphObject(const QString &fileName);

    //! Return true when the file contents or read status change.
    bool refresh();
    const QByteArray &contents() const { return sourceContents; }
    const QString &error() const { return readError; }
    const QString &iterationLabel() const { return sourceIterationLabel; }
    const QStringList &columns() const { return dataColumns; }
    QVector<Sample> readSamples(int column, qsizetype &malformedRows) const;

private:
    QString sourceFileName;
    QByteArray sourceContents;
    QString readError;
    QString sourceIterationLabel;
    QStringList dataColumns;
};

#endif // CONVERGENCE_GRAPH_OBJECT_H
