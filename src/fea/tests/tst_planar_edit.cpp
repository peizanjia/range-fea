#include <QtTest>
#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <memory>

#include "application.h"
#include "model_command_host.h"
#include "planar_edit.h"
#include "planar_region.h"
#include "session.h"
#include "solver_setup_checker.h"

namespace
{
Model triangle(bool quadratic = false)
{
    Model model;
    model.setName(QStringLiteral("Planar edit fixture"));
    model.addNode(RNode(0, 0, 0));
    model.addNode(RNode(2, 0, 0));
    model.addNode(RNode(0, 2, 0));
    if (quadratic)
    {
        model.addNode(RNode(1, 0, 0));
        model.addNode(RNode(1, 1, 0));
        model.addNode(RNode(0, 1, 0));
    }
    RElement element(quadratic ? R_ELEMENT_TRI2 : R_ELEMENT_TRI1);
    for (uint i = 0; i < element.size(); ++i) element.setNodeId(i, i);
    model.addElement(element, true);
    return model;
}

Model curvedSurface(bool quadrilateral)
{
    if (!quadrilateral)
    {
        Model model = triangle(true);
        model.getNode(3).set(1, -1, 0);
        return model;
    }
    Model model;
    const double coordinates[9][2] = {{0,0},{2,0},{2,2},{0,2},{1,-1},{2,1},{1,2},{0,1},{1,1}};
    RElement element(R_ELEMENT_QUAD2);
    for (uint i = 0; i < 9; ++i)
    {
        model.addNode(RNode(coordinates[i][0], coordinates[i][1], 0));
        element.setNodeId(i, i);
    }
    model.addElement(element, true);
    return model;
}
}

class TestPlanarEdit : public QObject
{
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> workspace;
    std::unique_ptr<Session> session;
private slots:
    void init()
    {
        workspace = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/planar-edit-XXXXXX"));
        QVERIFY(workspace->isValid());
        session = std::make_unique<Session>();
        QString error;
        QVERIFY2(session->openProject(workspace->path(), &error), qPrintable(error));
        Application::instance()->getApplicationSettings()->setNHistoryRecords(10);
    }
    void cleanup()
    {
        session.reset();
        workspace.reset();
    }
    void unsavedAppendAndUndo()
    {
        session->addModel(triangle());
        const auto stamp = session->modelCommandStamp(0);
        const uint nodePhysical = session->getModel(0).getNodePhysicalId(0);
        const uint facePhysical = session->getModel(0).getSurface(0).getPhysicalId();
        QPainterPath region;
        region.addRect(QRectF(3, 0, 1, 1));
        QString error;
        QSignalSpy changed(session.get(), &Session::modelChanged);
        QVERIFY2(PlanarEdit::appendSketch(*session, 0, region, &error), qPrintable(error));
        QVERIFY(session->getModel(0).getFileName().isEmpty());
        QVERIFY(session->getModel(0).getNNodes() > 3);
        QCOMPARE(session->getModel(0).getNodePhysicalId(0), nodePhysical);
        QCOMPARE(session->getModel(0).getSurface(0).getPhysicalId(), facePhysical);
        QCOMPARE(session->getModel(0).getUndoStackSize(), 1u);
        QCOMPARE(changed.count(), 1);
        const auto selected = session->getSelectedEntityIDs();
        QCOMPARE(selected.size(), 1);
        QCOMPARE(selected.first().getType(), R_ENTITY_GROUP_SURFACE);
        QCOMPARE(selected.first().getEid(), 1u);
        QVERIFY(session->modelCommandStamp(0).second > stamp.second);
        session->getModel(0).undo(0);
        QCOMPARE(session->getModel(0).getNNodes(), 3u);
        QCOMPARE(session->getModel(0).getNElements(), 1u);
    }
    void pointAndEdgeReuse()
    {
        session->addModel(triangle());
        QString error;
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {0}, &error), qPrintable(error));
        QCOMPARE(session->getModel(0).getNNodes(), 3u);
        QCOMPARE(session->getModel(0).getNPoints(), 1u);
        QCOMPARE(session->getSelectedEntityIDs().size(), 1);
        QCOMPARE(session->getSelectedEntityIDs().first().getType(), R_ENTITY_GROUP_POINT);
        QCOMPARE(session->getModel(0).getPoint(0).getVolume(), 0.0);
        const auto first = session->modelCommandStamp(0);
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {0}, &error), qPrintable(error));
        QCOMPARE(session->modelCommandStamp(0), first);
        QCOMPARE(session->getModel(0).getNPoints(), 1u);
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {1, 0}, &error), qPrintable(error));
        QCOMPARE(session->getModel(0).getNLines(), 1u);
        QCOMPARE(session->getModel(0).getLine(0).getCrossArea(), 0.0);
        const uint edgeId = session->getModel(0).getLine(0).get(0);
        QCOMPARE(session->getModel(0).getElement(edgeId).getNodeId(0), 0u);
        QCOMPARE(session->getModel(0).getElement(edgeId).getNodeId(1), 1u);
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {0, 1}, &error), qPrintable(error));
        QCOMPARE(session->getModel(0).getNLines(), 1u);
        QCOMPARE(session->getModel(0).getNElements(), 3u);
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_LINE, 0));
        QCOMPARE(session->getSelectedEntityIDs().size(), 1);
    }
    void sketchMeshSizingAndQuadraticOrder()
    {
        session->addModel(Model()); session->addModel(Model());
        QPainterPath region; region.addRect(0,0,1,1);
        QString error;
        QVERIFY2(PlanarEdit::appendSketch(*session,0,region,&error,0.2),qPrintable(error));
        QVERIFY2(PlanarEdit::appendSketch(*session,1,region,&error,0.1,true),qPrintable(error));
        QVERIFY(session->getModel(1).getSurface(0).size()>session->getModel(0).getSurface(0).size());
        QCOMPARE(session->getModel(0).getElement(session->getModel(0).getSurface(0).get(0)).getType(),R_ELEMENT_TRI1);
        QCOMPARE(session->getModel(1).getElement(session->getModel(1).getSurface(0).get(0)).getType(),R_ELEMENT_TRI2);
        for (uint i=0;i<session->getModel(1).getNLines();++i)
            QCOMPARE(session->getModel(1).getElement(session->getModel(1).getLine(i).get(0)).getType(),R_ELEMENT_TRUSS2);
        session->addModel(Model());
        const auto stamp=session->modelCommandStamp(2);
        QVERIFY(!PlanarEdit::appendSketch(*session,2,region,&error,1e-12,true));
        QCOMPARE(session->modelCommandStamp(2),stamp);
        QCOMPARE(session->getModel(2).getNElements(),0u);
        QCOMPARE(session->getModel(2).getUndoStackSize(),0u);
    }
    void rejectsOverlapAndContactWithoutMutation_data()
    {
        QTest::addColumn<QRectF>("rectangle");
        QTest::addColumn<int>("surfaceType");
        QTest::newRow("partial-overlap") << QRectF(0.5, 0.5, 2, 1) << 0;
        QTest::newRow("inside-existing") << QRectF(0.2, 0.2, 0.2, 0.2) << 0;
        QTest::newRow("contains-existing") << QRectF(-1, -1, 4, 4) << 0;
        QTest::newRow("shared-edge") << QRectF(0, -1, 1, 1) << 0;
        QTest::newRow("isolated-point") << QRectF(2, -1, 1, 1) << 0;
        QTest::newRow("tri2-curved-overlap") << QRectF(0.45, -0.8, 0.1, 0.08) << 1;
        QTest::newRow("tri2-curved-point-contact") << QRectF(0.4, -0.85, 0.1, 0.1) << 1;
        QTest::newRow("tri2-curved-tangency") << QRectF(0.9, -1.1, 0.2, 0.1) << 1;
        QTest::newRow("quad2-curved-overlap") << QRectF(0.45, -0.8, 0.1, 0.08) << 2;
        QTest::newRow("quad2-curved-point-contact") << QRectF(0.4, -0.85, 0.1, 0.1) << 2;
        QTest::newRow("quad2-curved-tangency") << QRectF(0.9, -1.1, 0.2, 0.1) << 2;
    }
    void rejectsOverlapAndContactWithoutMutation()
    {
        QFETCH(QRectF, rectangle);
        QFETCH(int, surfaceType);
        Model original = surfaceType ? curvedSurface(surfaceType == 2) : triangle();
        auto material = RMaterial::generateDefault(); material.setName(QStringLiteral("Preserved face material"));
        original.getSurface(0).setMaterial(material);
        original.getSurface(0).setThickness(0.013);
        original.getSurface(0).addBoundaryCondition(RBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
        session->addModel(original);
        session->setModelSelected(0, true);
        const auto stamp = session->modelCommandStamp(0);
        const auto selected = session->getSelectedEntityIDs();
        const uint physical = session->getModel(0).getSurface(0).getPhysicalId();
        QSignalSpy changed(session.get(), &Session::modelChanged);
        QPainterPath region; region.addRect(rectangle);
        QString error;
        QVERIFY(!PlanarEdit::appendSketch(*session, 0, region, &error));
        QVERIFY(error.contains(QStringLiteral("same sketch")));
        QVERIFY(error.contains(QStringLiteral("Apply")));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(session->modelCommandStamp(0), stamp);
        QCOMPARE(session->getSelectedEntityIDs(), selected);
        const auto &model = session->getModel(0);
        QCOMPARE(model.getNNodes(), original.getNNodes());
        QCOMPARE(model.getNElements(), original.getNElements());
        QCOMPARE(model.getNSurfaces(), 1u); QCOMPARE(model.getNLines(), 0u); QCOMPARE(model.getNPoints(), 0u);
        QCOMPARE(model.getUndoStackSize(), 0u);
        QCOMPARE(model.getSurface(0).getPhysicalId(), physical);
        QCOMPARE(model.getSurface(0).getThickness(), 0.013);
        QCOMPARE(model.getSurface(0).getMaterial().getName(), QStringLiteral("Preserved face material"));
        QVERIFY(model.getSurface(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
        for (uint i = 0; i < model.getNNodes(); ++i)
        {
            QCOMPARE(model.getNode(i).getX(), original.getNode(i).getX());
            QCOMPARE(model.getNode(i).getY(), original.getNode(i).getY());
            QCOMPARE(model.getNode(i).getZ(), original.getNode(i).getZ());
        }
    }
    void permitsSeparatedIslandInsideExistingHole()
    {
        Model model;
        QPainterPath outer, hole;
        outer.addRect(0, 0, 10, 10); hole.addRect(2, 2, 6, 6);
        QString error;
        QVERIFY2(PlanarRegion::append(model, PlanarRegion::subtract(outer, hole), &error), qPrintable(error));
        auto material = RMaterial::generateDefault(); material.setName(QStringLiteral("Existing perforated plate"));
        model.getSurface(0).setMaterial(material);
        const uint nodes = model.getNNodes(), elements = model.getNElements();
        session->addModel(model);
        const auto stamp = session->modelCommandStamp(0);
        const uint physical = session->getModel(0).getSurface(0).getPhysicalId();
        QPainterPath island; island.addRect(3, 3, 2, 2);
        QVERIFY2(PlanarEdit::appendSketch(*session, 0, island, &error), qPrintable(error));
        const auto &updated = session->getModel(0);
        QCOMPARE(updated.getNSurfaces(), 2u);
        QVERIFY(updated.getNNodes() > nodes); QVERIFY(updated.getNElements() > elements);
        QCOMPARE(updated.getSurface(0).getPhysicalId(), physical);
        QCOMPARE(updated.getSurface(0).getMaterial().getName(), QStringLiteral("Existing perforated plate"));
        QCOMPARE(updated.getUndoStackSize(), 1u);
        QVERIFY(session->modelCommandStamp(0).second > stamp.second);
        for (uint i = 0; i < elements; ++i)
        {
            QCOMPARE(updated.getElement(i).getType(), model.getElement(i).getType());
            for (uint n = 0; n < updated.getElement(i).size(); ++n)
                QCOMPARE(updated.getElement(i).getNodeId(n), model.getElement(i).getNodeId(n));
        }
        const auto accepted = session->modelCommandStamp(0);
        QPainterPath touchesHole; touchesHole.addRect(2, 5, 1, 1);
        QVERIFY(!PlanarEdit::appendSketch(*session, 0, touchesHole, &error));
        QCOMPARE(session->modelCommandStamp(0), accepted);
        QCOMPARE(session->getModel(0).getNSurfaces(), 2u);
    }
    void quadraticOrderAndRejectedSelection()
    {
        session->addModel(triangle(true));
        QString error;
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {3, 1, 0}, &error), qPrintable(error));
        const auto &model = session->getModel(0);
        const auto &edge = model.getElement(model.getLine(0).get(0));
        QCOMPARE(edge.getType(), R_ELEMENT_TRUSS2);
        QCOMPARE(edge.getNodeId(0), 0u);
        QCOMPARE(edge.getNodeId(1), 1u);
        QCOMPARE(edge.getNodeId(2), 3u);
        const auto stamp = session->modelCommandStamp(0);
        const uint undo = model.getUndoStackSize();
        for (const QList<uint> &nodes : {QList<uint>{0, 1}, {0, 4}, {0, 0}, {99}, {}})
            QVERIFY(!PlanarEdit::selectMeshTarget(*session, 0, nodes, &error));
        QPainterPath empty;
        QVERIFY(!PlanarEdit::appendSketch(*session, 0, empty, &error));
        QCOMPARE(session->modelCommandStamp(0), stamp);
        QCOMPARE(session->getModel(0).getUndoStackSize(), undo);
        QCOMPARE(session->getModel(0).getNElements(), 2u);
    }
    void rawTargetsReplaceSelectionAcrossDocuments()
    {
        session->addModel(triangle());
        session->addModel(triangle());
        session->setModelSelected(0, true);
        session->setModelSelected(1, true);
        QString error;
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {0, 1}, &error), qPrintable(error));
        QCOMPARE(session->getSelectedEntityIDs().size(), 1);
        QCOMPARE(session->getSelectedEntityIDs().first().getMid(), 0u);
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {1, 2}, &error), qPrintable(error));
        QCOMPARE(session->getSelectedEntityIDs().size(), 1);
        QCOMPARE(session->getSelectedEntityIDs().first().getEid(), 1u);
        session->setModelSelected(1, true);
        const auto revision = session->modelCommandStamp(0);
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {1, 0}, &error), qPrintable(error));
        QCOMPARE(session->modelCommandStamp(0), revision);
        QCOMPARE(session->getSelectedEntityIDs().size(), 1);
        QCOMPARE(session->getSelectedEntityIDs().first().getMid(), 0u);
        QCOMPARE(session->getSelectedEntityIDs().first().getEid(), 0u);
    }
    void staleCandidateAndBusySession()
    {
        session->addModel(triangle());
        const auto stamp = session->modelCommandStamp(0);
        RModel candidate(session->getModel(0));
        session->invalidateModelCommands(0);
        QString error;
        QVERIFY(!session->publishPlanarCandidate(stamp, candidate, QStringLiteral("stale"), &error));
        session->lock();
        const bool accepted = PlanarEdit::selectMeshTarget(*session, 0, {0}, &error);
        session->unlock();
        QVERIFY(!accepted);
        QCOMPARE(session->getModel(0).getNPoints(), 0u);
        QCOMPARE(session->getModel(0).getUndoStackSize(), 0u);
    }
    void planarHelpersDoNotRequireMaterials()
    {
        session->addModel(Model());
        QPainterPath path;
        path.addRect(QRectF(0, 0, 1, 1));
        QString error;
        QVERIFY2(PlanarEdit::appendSketch(*session, 0, path, &error), qPrintable(error));
        RModel model(session->getModel(0));
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        RMaterial material;
        // A nonempty material passes the missing-material gate; the checker can
        // separately warn that its physical-property list is incomplete.
        material.setName("Test concrete");
        material.add(RMaterialProperty(RMaterialProperty::Density));
        model.getSurface(0).setMaterial(material);
        QStringList warnings, errors;
        SolverSetupChecker(model).perform(warnings, errors);
        const QString materialWarning = warnings.filter("Test concrete").value(0);
        QVERIFY(materialWarning.contains(model.getSurface(0).getName()));
        QVERIFY(materialWarning.contains(RMaterialProperty::getName(RMaterialProperty::ThermalExpansionCoefficient)));
        QVERIFY(!materialWarning.contains(RMaterialProperty::getName(RMaterialProperty::Density)));
        for (const auto &message : errors)
            QVERIFY2(!message.contains(QStringLiteral("material"), Qt::CaseInsensitive), qPrintable(message));

        model.getLine(0).setCrossArea(1.0);
        SolverSetupChecker(model).perform(warnings, errors);
        QVERIFY(errors.join('\n').contains(QStringLiteral("material"), Qt::CaseInsensitive));
        model.getLine(0).setCrossArea(0.0);
        model.getPoint(0).setVolume(1.0);
        SolverSetupChecker(model).perform(warnings, errors);
        QVERIFY(errors.join('\n').contains(QStringLiteral("material"), Qt::CaseInsensitive));
        model.getPoint(0).setVolume(0.0);
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_HEAT));
        SolverSetupChecker(model).perform(warnings, errors);
        QVERIFY(errors.join('\n').contains(QStringLiteral("material"), Qt::CaseInsensitive));
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.getSurface(0).setStructuralFormulation(RElementFormulation::Axisymmetric);
        SolverSetupChecker(model).perform(warnings, errors);
        QVERIFY(errors.join('\n').contains(QStringLiteral("material"), Qt::CaseInsensitive));
    }
    void notificationCanCloseOrCompactModel()
    {
        session->addModel(triangle());
        session->addModel(triangle());
        const auto identity = session->modelCommandStamp(1).first;
        const auto compact = connect(session.get(), &Session::modelChanged, this, [this](uint id) {
            if (id == 1) session->removeModel(0);
        });
        QString error;
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 1, {0}, &error), qPrintable(error));
        disconnect(compact);
        QCOMPARE(session->findModelByCommandIdentity(identity), 0u);
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_POINT, 0));
        connect(session.get(), &Session::entitySelectionChanged, this,
                [this](uint, REntityGroupType, uint, bool) { session->removeModel(0); });
        QVERIFY2(PlanarEdit::selectMeshTarget(*session, 0, {1}, &error), qPrintable(error));
        QCOMPARE(session->getNModels(), 0u);
    }
};

int runPlanarEditTests(int argc, char **argv)
{
    TestPlanarEdit test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_planar_edit.moc"
