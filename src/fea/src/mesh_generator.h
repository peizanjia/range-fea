#ifndef MESH_GENERATOR_H
#define MESH_GENERATOR_H

#include <atomic>
#include <memory>

#include <QPair>
#include <QString>
#include <rbl_job.h>

class Model;

class MeshGenerator : public RJob
{
    Q_OBJECT

public:
    MeshGenerator(std::unique_ptr<Model> snapshot, const QPair<QString, quint64> &sourceStamp,
                  const QString &sessionEpoch);
    ~MeshGenerator() override;

protected:
    int perform() override final;

private:
    enum class State { Pending, Cancelled, Publishing };
    std::atomic<State> state{State::Pending};
    std::unique_ptr<Model> snapshot;
    const QPair<QString, quint64> sourceStamp;
    const QString sessionEpoch;
};

#endif // MESH_GENERATOR_H
