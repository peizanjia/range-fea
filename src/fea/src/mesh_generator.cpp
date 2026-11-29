#include <exception>

#include <QScopeGuard>
#include <QThread>
#include <rbl_logger.h>
#include <rml_mesh_generator.h>

#include "application.h"
#include "mesh_generator.h"

MeshGenerator::MeshGenerator(std::unique_ptr<Model> snapshot, const QPair<QString, quint64> &sourceStamp,
                             const QString &sessionEpoch)
    : snapshot(std::move(snapshot))
    , sourceStamp(sourceStamp)
    , sessionEpoch(sessionEpoch)
{
    connect(this, &RJob::canceled, this, [this] {
        State pending = State::Pending;
        this->state.compare_exchange_strong(pending, State::Cancelled);
    }, Qt::DirectConnection);
}

MeshGenerator::~MeshGenerator() = default;

int MeshGenerator::perform()
{
    if (this->state.load() == State::Cancelled)
        return 1;

    Model &model = *this->snapshot;
    const RMeshInput options = model.getMeshInput();
    RLogger::info("Generating 3D mesh for model '%s'\n", qPrintable(model.getName()));
    RLogger::indent();
    const auto unindent = qScopeGuard([] { RLogger::unindent(); });
    try
    {
        if (options.getSurfaceIntegrityCheck())
        {
            const uint intersected = model.breakIntersectedElements(10);
            if (intersected > 0)
                RLogger::warning("Number of intersected elements found = %u.\n", intersected);
        }
        RMeshGenerator::generate(options, model);
        if (model.getNVolumes() == 0)
        {
            RLogger::error("The generated mesh contains no volume elements.\n");
            return 1;
        }
        model.clearEdgeNodes();
        if (!model.consolidate(Model::ConsolidateEdgeElements | Model::ConsolidateHoleElements |
                               Model::ConsolidateSliverElements))
            return 1;
        // Consolidation recomputes mesh defaults. Keep the accepted options for the next edit.
        model.setMeshInput(options);
    }
    catch (const RError &error)
    {
        RLogger::error("Failed to generate 3D mesh: %s\n", qPrintable(error.getMessage()));
        return 1;
    }
    catch (const std::exception &error)
    {
        RLogger::error("Failed to generate 3D mesh: %s\n", error.what());
        return 1;
    }

    auto *session = Application::instance()->getSession();
    QString error;
    bool published = false;
    const auto publish = [&] {
        State pending = State::Pending;
        if (!this->state.compare_exchange_strong(pending, State::Publishing))
        {
            error = tr("Mesh generation was cancelled.");
            return;
        }
        published = session->publishGeneratedMesh(this->sourceStamp, this->sessionEpoch, model, &error);
    };
    if (QThread::currentThread() == session->thread())
        publish();
    else if (!QMetaObject::invokeMethod(session, publish, Qt::BlockingQueuedConnection))
        error = tr("The document thread could not accept the mesh.");

    if (!published)
        RLogger::warning("%s\n", qPrintable(error));
    return published ? 0 : 1;
}
