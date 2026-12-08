#include <QtTest>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QAction>
#include <QComboBox>
#include <QStandardItemModel>
#include <QSignalSpy>
#include <QPointer>
#include <QTabWidget>
#include <QScopeGuard>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QToolButton>
#include <QMessageBox>
#include <QTimer>

#include "application.h"
#include "planar_canvas.h"
#include "planar_gmsh.h"
#include "session.h"
#include "sub_window.h"
#include "model_tree.h"
#include "bc_manager_tree.h"
#include "bc_tree.h"

namespace
{
Model triangleFixture(bool quadratic=false, bool grouped=true)
{
    Model model;
    model.setName(QStringLiteral("Planar canvas fixture"));
    const QVector<QPointF> nodes={{0,0},{2,0},{0,2},{1,-0.4},{1.2,1.2},{-0.4,1}};
    model.setNNodes(quadratic ? 6 : 3);
    for (uint i=0;i<model.getNNodes();++i) model.setNode(i,RNode(nodes[int(i)].x(),nodes[int(i)].y(),0));
    model.setNElements(1);
    RElement triangle(quadratic ? R_ELEMENT_TRI2 : R_ELEMENT_TRI1);
    for (uint i=0;i<triangle.size();++i) triangle.setNodeId(i,i);
    model.setElement(0,triangle);
    if (grouped)
    {
        model.setNSurfaces(1);
        model.getSurface(0).add(0);
        model.setVisible(R_ENTITY_GROUP_SURFACE,0,true);
        model.setSelected(R_ENTITY_GROUP_SURFACE,0,false);
    }
    return model;
}

void prepare(PlanarCanvas &canvas)
{
    canvas.resize(1000,700);
    canvas.show();
    QCoreApplication::processEvents();
    canvas.fitModel();
    canvas.findChild<QAction *>(QStringLiteral("planarSnap"))->setChecked(false);
}

void clickWorld(PlanarCanvas &canvas, const QPointF &point, Qt::KeyboardModifiers modifiers=Qt::NoModifier)
{
    QTest::mouseClick(&canvas,Qt::LeftButton,modifiers,canvas.worldToCanvas(point).toPoint());
}

void rectangle(PlanarCanvas &canvas, const QPointF &a, const QPointF &b)
{
    canvas.setTool(PlanarCanvas::Tool::Rectangle);
    clickWorld(canvas,a); clickWorld(canvas,b);
}

Model manyLoadedEdgesFixture()
{
    Model model;
    model.setName(QStringLiteral("Whole model selection regression"));
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    for (int side=0;side<4;++side)
        for (int i=0;i<12;++i)
        {
            const double t=double(i)/6;
            const QPointF point=side==0 ? QPointF(t,0) : side==1 ? QPointF(2,t) :
                                side==2 ? QPointF(2-t,2) : QPointF(0,2-t);
            model.addNode(RNode(point.x(),point.y(),0));
        }
    model.setNSurfaces(1);
    for (const QList<uint> &nodes : {QList<uint>{0,12,24},QList<uint>{0,24,36}})
    {
        RElement triangle(R_ELEMENT_TRI1);
        for (uint i=0;i<3;++i) triangle.setNodeId(i,nodes[int(i)]);
        model.addElement(triangle,true,0);
    }
    model.setVisible(R_ENTITY_GROUP_SURFACE,0,true);
    for (uint edge=0;edge<48;++edge)
    {
        RLine line; line.setName(QStringLiteral("Load segment boundary edge %1").arg(edge+1));
        RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
        for (uint i=0;i<force.size();++i)
        {
            auto &component=force.getComponent(i);
            component.add(0,component.getType()==R_VARIABLE_FORCE_Y ? -10 : 0);
            component.setEnabled(true);
        }
        line.addBoundaryCondition(force); model.addLine(line);
        RElement element(R_ELEMENT_TRUSS1); element.setNodeId(0,edge); element.setNodeId(1,(edge+1)%48);
        model.addElement(element,true,edge);
        model.setVisible(R_ENTITY_GROUP_LINE,edge,true);
    }
    // Imported RBM files can already carry selected entity flags when the tree
    // is populated. Preserve that startup state to reproduce aggregate-row feedback.
    model.setSelected(true);
    return model;
}
}

class TestPlanarCanvas : public QObject
{
    Q_OBJECT
private slots:
    void cleanup() { Application::instance()->getSession()->clear(); }

    void booleanDraftRequiresExplicitApplyAndKeepsFailedDraft()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture());
        const auto stamp=session->modelCommandStamp(0);
        PlanarCanvas canvas(0); prepare(canvas);
        QSignalSpy committed(&canvas,&PlanarCanvas::sketchCommitted);
        rectangle(canvas,{0,0},{2,2});
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        canvas.setTool(PlanarCanvas::Tool::Circle);
        clickWorld(canvas,{1,1}); clickWorld(canvas,{1.4,1});
        QVERIFY(!canvas.sketchRegion().contains({1,1}));
        QVERIFY(canvas.sketchRegion().contains({0.2,0.2}));
        QCOMPARE(committed.count(),0);
        QCOMPARE(session->getModel(0).getNElements(),1u);
        QCOMPARE(session->modelCommandStamp(0),stamp);
        canvas.findChild<QAction *>(QStringLiteral("planarApply"))->trigger();
        QCOMPARE(committed.count(),1);
        QVERIFY(!canvas.sketchRegion().isEmpty());
        QVERIFY(!qvariant_cast<QPainterPath>(committed.first().first()).contains({1,1}));
        canvas.clearSketch();
        QVERIFY(canvas.sketchRegion().isEmpty());
        QVERIFY(!canvas.findChild<QAction *>(QStringLiteral("planarApply"))->isEnabled());
    }

    void intersectionAndUndoUseContourOrder()
    {
        Application::instance()->getSession()->addModel(triangleFixture());
        PlanarCanvas canvas(0); prepare(canvas);
        rectangle(canvas,{0,0},{2,2});
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Intersect);
        rectangle(canvas,{1,1},{2,2});
        QVERIFY(canvas.sketchRegion().contains({1.5,1.5}));
        QVERIFY(!canvas.sketchRegion().contains({0.5,0.5}));
        canvas.findChild<QAction *>(QStringLiteral("planarUndoContour"))->trigger();
        QVERIFY(canvas.sketchRegion().contains({0.5,0.5}));
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        rectangle(canvas,{0,0},{2,2});
        QVERIFY(canvas.sketchRegion().isEmpty());
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Unite);
        rectangle(canvas,{0,0},{1,1});
        QVERIFY(canvas.sketchRegion().contains({0.5,0.5}));
    }

    void closedPolylineAndEscape()
    {
        Application::instance()->getSession()->addModel(triangleFixture());
        PlanarCanvas canvas(0); prepare(canvas);
        canvas.setTool(PlanarCanvas::Tool::Polyline);
        clickWorld(canvas,{0,0}); clickWorld(canvas,{2,0}); clickWorld(canvas,{0,2});
        QTest::keyClick(&canvas,Qt::Key_Return);
        QVERIFY(canvas.sketchRegion().contains({0.3,0.3}));
        QVERIFY(!canvas.sketchRegion().contains({1.5,1.5}));
        const QPainterPath finished=canvas.sketchRegion();
        clickWorld(canvas,{0.2,0.2}); clickWorld(canvas,{1,0.2});
        QTest::keyClick(&canvas,Qt::Key_Escape);
        QCOMPARE(canvas.sketchRegion(),finished);
    }

    void surfaceSelectionUsesSessionAndAutoDoesNotCreateGroups()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture());
        PlanarCanvas canvas(0); prepare(canvas);
        QSignalSpy picked(&canvas,&PlanarCanvas::entityPicked);
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        clickWorld(canvas,{0.3,0.3});
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
        QCOMPARE(picked.count(),1); QCOMPARE(targets.count(),0);
        clickWorld(canvas,{0.3,0.3},Qt::ControlModifier);
        QVERIFY(!session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
        const QImage unselected=canvas.grab().toImage();
        session->setEntitySelected(0,R_ENTITY_GROUP_SURFACE,0,true);
        QCoreApplication::processEvents();
        QVERIFY(canvas.grab().toImage()!=unselected);
    }

    void quadraticMidsidePointAndCurvedEdgeArePickable()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture(true));
        PlanarCanvas canvas(0); prepare(canvas);
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Point);
        clickWorld(canvas,{1,-0.4});
        QCOMPARE(targets.count(),0);
        QVERIFY(canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->isEnabled());
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.takeFirst().first()),QList<uint>({3}));
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Line);
        clickWorld(canvas,{1,-0.4});
        QCOMPARE(targets.count(),0);
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.takeFirst().first()),QList<uint>({0,1,3}));
        QCOMPARE(session->getModel(0).getNLines(),0u);
        QCOMPARE(session->getModel(0).getNPoints(),0u);
        // A true quadratic boundary contains this point below the corner chord.
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Surface);
        clickWorld(canvas,{1,-0.2});
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
    }

    void hiddenImportIsShownLocallyWithoutChangingVisibility()
    {
        auto *session=Application::instance()->getSession();
        Model model=triangleFixture(); model.setVisible(R_ENTITY_GROUP_SURFACE,0,false);
        session->addModel(model);
        const auto stamp=session->modelCommandStamp(0);
        PlanarCanvas canvas(0); prepare(canvas);
        auto *showHidden=canvas.findChild<QAction *>(QStringLiteral("planarShowHidden"));
        QVERIFY(showHidden->isChecked());
        QVERIFY(!session->getModel(0).getVisible(R_ENTITY_GROUP_SURFACE,0));
        clickWorld(canvas,{0.3,0.3});
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
        showHidden->setChecked(false);
        clickWorld(canvas,{0.3,0.3});
        QVERIFY(!session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
        QCOMPARE(session->modelCommandStamp(0),stamp);
        QVERIFY(!session->getModel(0).getVisible(R_ENTITY_GROUP_SURFACE,0));
    }

    void coordinateMappingRemainsInvertible()
    {
        Application::instance()->getSession()->addModel(triangleFixture());
        PlanarCanvas canvas(0); prepare(canvas);
        const QPointF point(0.347,1.257);
        QVERIFY(QLineF(canvas.canvasToWorld(canvas.worldToCanvas(point)),point).length()<1.0e-12);
        QVERIFY(canvas.worldToCanvas({0,1}).y()<canvas.worldToCanvas({0,0}).y());
    }

    void typedCoordinatesPreserveMillimeterDimensions()
    {
        Application::instance()->getSession()->addModel(Model());
        PlanarCanvas canvas(0); prepare(canvas);
        auto *coordinates=canvas.findChild<QAction *>("planarCoordinates");
        QVERIFY(coordinates);
        const auto enter=[&](const QList<double> &values) {
            coordinates->trigger();
            auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto fields=dialog->findChildren<QDoubleSpinBox *>();
            QCOMPARE(fields.size(),values.size());
            for (int i=0;i<values.size();++i) fields[i]->setValue(values[i]);
            dialog->accept();
        };
        canvas.setTool(PlanarCanvas::Tool::Rectangle);
        enter({0,0}); enter({.1,.04});
        QCOMPARE(canvas.sketchRegion().boundingRect(),QRectF(0,0,.1,.04));
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        canvas.setTool(PlanarCanvas::Tool::Circle);
        enter({.05,.02}); enter({.005});
        QVERIFY(!canvas.sketchRegion().contains({.05,.02}));
        QVERIFY(canvas.sketchRegion().contains({.056,.02}));
    }

    void millimeterCircularHoleSurvivesApply()
    {
        auto *session=Application::instance()->getSession();
        Model model=triangleFixture();
        for (uint i=0;i<model.getNNodes();++i)
            model.setNode(i,RNode(model.getNode(i).getX()*0.01,model.getNode(i).getY()*0.01,0));
        session->addModel(model);
        PlanarCanvas canvas(0); prepare(canvas);
        rectangle(canvas,{0,0},{0.02,0.02});
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        canvas.setTool(PlanarCanvas::Tool::Circle);
        clickWorld(canvas,{0.01,0.01}); clickWorld(canvas,{0.011,0.01});
        const auto region=canvas.sketchRegion();
        // Qt's contains() has an absolute tolerance for tiny SI-space chords.
        // Use the same transform as actual painting to verify the visible hole.
        const auto screenRegion=canvas.worldTransform().map(region);
        QVERIFY(!screenRegion.contains(canvas.worldToCanvas({0.01,0.01})));
        QVERIFY(screenRegion.contains(canvas.worldToCanvas({0.0115,0.01})));
        QVERIFY(screenRegion.contains(canvas.worldToCanvas({0.001,0.001})));
        QSignalSpy committed(&canvas,&PlanarCanvas::sketchCommitted);
        canvas.findChild<QAction *>(QStringLiteral("planarApply"))->trigger();
        QCOMPARE(committed.count(),1);
        QVERIFY(!canvas.worldTransform().map(qvariant_cast<QPainterPath>(committed.first().first()))
                     .contains(canvas.worldToCanvas({0.01,0.01})));
    }

    void entityPicksClearOtherDocumentsAndRawTargetsWaitForAcceptance()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture());
        session->addModel(triangleFixture(true));
        session->setModelSelected(0,true);
        PlanarCanvas canvas(1); prepare(canvas);
        clickWorld(canvas,{0.3,0.3});
        QVERIFY(!session->isModelSelected(0));
        QVERIFY(session->getModel(1).getSelected(R_ENTITY_GROUP_SURFACE,0));
        session->setModelSelected(0,true);
        clickWorld(canvas,{0.3,0.3},Qt::ControlModifier);
        QVERIFY(!session->isModelSelected(0));
        QVERIFY(!session->getModel(1).getSelected(R_ENTITY_GROUP_SURFACE,0));
        session->setModelSelected(0,true);
        session->setModelSelected(1,true);
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Point);
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        clickWorld(canvas,{1,-0.4});
        QCOMPARE(targets.count(),0);
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        // No host accepts this request: both prior selections must survive.
        QVERIFY(session->isModelSelected(0));
        QVERIFY(session->isModelSelected(1));
        session->setModelSelected(0,true);
        session->setModelSelected(1,true);
        clickWorld(canvas,{1,-0.4},Qt::ControlModifier);
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QVERIFY(session->isModelSelected(0));
        QVERIFY(session->getModel(1).getSelected(R_ENTITY_GROUP_SURFACE,0));
    }

    void synchronousHostRefreshDoesNotInvalidateSignalPayloads()
    {
        Application::instance()->getSession()->addModel(triangleFixture(true));
        PlanarCanvas canvas(0); prepare(canvas);
        rectangle(canvas,{0,0},{1,1});
        connect(&canvas,&PlanarCanvas::sketchCommitted,&canvas,&PlanarCanvas::clearSketch);
        QSignalSpy committed(&canvas,&PlanarCanvas::sketchCommitted);
        canvas.findChild<QAction *>(QStringLiteral("planarApply"))->trigger();
        QCOMPARE(committed.count(),1);
        QVERIFY(canvas.sketchRegion().isEmpty());
        QVERIFY(qvariant_cast<QPainterPath>(committed.first().first()).contains({0.5,0.5}));
        connect(&canvas,&PlanarCanvas::meshTargetPicked,&canvas,&PlanarCanvas::refreshModel);
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        canvas.setTool(PlanarCanvas::Tool::Select);
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Line);
        clickWorld(canvas,{1,-0.4});
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.first().first()),QList<uint>({0,1,3}));
    }

    void applyResetsBooleanAndCuttingRequiresDraftBase()
    {
        Application::instance()->getSession()->addModel(triangleFixture());
        PlanarCanvas canvas(0); prepare(canvas);
        auto *operation=canvas.findChild<QComboBox *>(QStringLiteral("planarBooleanOperation"));
        auto *items=qobject_cast<QStandardItemModel *>(operation->model());
        QVERIFY(!items->item(1)->isEnabled());
        QVERIFY(!items->item(2)->isEnabled());
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        QCOMPARE(operation->currentIndex(),0);
        rectangle(canvas,{0,0},{2,2});
        QVERIFY(items->item(1)->isEnabled()); QVERIFY(items->item(2)->isEnabled());
        canvas.setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
        canvas.setTool(PlanarCanvas::Tool::Circle);
        clickWorld(canvas,{1,1}); clickWorld(canvas,{1.4,1});
        QVERIFY(!canvas.sketchRegion().contains({1,1}));
        connect(&canvas,&PlanarCanvas::sketchCommitted,&canvas,&PlanarCanvas::clearSketch);
        canvas.findChild<QAction *>(QStringLiteral("planarApply"))->trigger();
        QCOMPARE(operation->currentIndex(),0);
        QVERIFY(!items->item(1)->isEnabled()); QVERIFY(!items->item(2)->isEnabled());
        QVERIFY(canvas.sketchRegion().isEmpty());
    }

    void quadraticQuadrilateralRetainsItsCenterAndCurvedEdges()
    {
        auto *session=Application::instance()->getSession();
        Model model;
        const QVector<QPointF> nodes={{0,0},{2,0},{2,2},{0,2},{1,-0.4},{2.3,1},{1,2.4},{-0.2,1},{1,1}};
        for (const auto &point : nodes) model.addNode(RNode(point.x(),point.y(),0));
        RElement quad(R_ELEMENT_QUAD2);
        for (uint i=0;i<quad.size();++i) quad.setNodeId(i,i);
        model.setNElements(1); model.setElement(0,quad);
        model.setNSurfaces(1); model.getSurface(0).add(0);
        model.setVisible(R_ENTITY_GROUP_SURFACE,0,true);
        session->addModel(model);
        PlanarCanvas canvas(0); prepare(canvas);
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Line);
        clickWorld(canvas,{1,-0.4});
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.takeFirst().first()),QList<uint>({0,1,4}));
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Point);
        clickWorld(canvas,{1,1});
        canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"))->trigger();
        QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.takeFirst().first()),QList<uint>({8}));
    }

    void bareTargetIsTemporaryUntilExplicitCreateAndClearsOnChanges()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture(true));
        const auto stamp=session->modelCommandStamp(0);
        PlanarCanvas canvas(0); prepare(canvas);
        canvas.setSelectionMode(PlanarCanvas::SelectionMode::Point);
        auto *create=canvas.findChild<QAction *>(QStringLiteral("planarCreateRegion"));
        QSignalSpy targets(&canvas,&PlanarCanvas::meshTargetPicked);
        clickWorld(canvas,{1,-0.4});
        QCOMPARE(targets.count(),0); QVERIFY(create->isEnabled());
        QCOMPARE(session->modelCommandStamp(0),stamp); QCOMPARE(session->getModel(0).getNPoints(),0u);
        QTest::keyClick(&canvas,Qt::Key_Escape); QVERIFY(!create->isEnabled());
        clickWorld(canvas,{1,-0.4}); canvas.refreshModel(); QVERIFY(!create->isEnabled());
        clickWorld(canvas,{1,-0.4}); canvas.setSelectionMode(PlanarCanvas::SelectionMode::Line);
        QVERIFY(!create->isEnabled());
        clickWorld(canvas,{1,-0.4}); QVERIFY(create->isEnabled());
        create->trigger(); QCOMPARE(targets.count(),1);
        QCOMPARE(qvariant_cast<QList<uint>>(targets.first().first()),QList<uint>({0,1,3}));
    }

    void closingFirstDocumentKeepsSecondWindowCanvasUsable()
    {
        auto *session=Application::instance()->getSession();
        session->addModel(triangleFixture());
        session->addModel(triangleFixture(true));
        const QString secondIdentity=session->modelCommandStamp(1).first;
        QPointer<SubWindow> secondWindow;
        for (auto *window : Application::instance()->getMainWindow()->findChildren<SubWindow *>())
            if (window->getModelID()==1) secondWindow=window;
        QVERIFY(secondWindow);
        QPointer<PlanarCanvas> secondCanvas=secondWindow->findChild<PlanarCanvas *>();
        QVERIFY(secondCanvas);
        session->removeModel(0);
        QCoreApplication::processEvents();
        QVERIFY(secondWindow); QVERIFY(secondCanvas);
        QCOMPARE(secondWindow->getModelID(),0u);
        QCOMPARE(secondCanvas->getModelID(),0u);
        QCOMPARE(session->modelCommandStamp(0).first,secondIdentity);
        prepare(*secondCanvas);
        secondCanvas->setSelectionMode(PlanarCanvas::SelectionMode::Surface);
        clickWorld(*secondCanvas,{0.3,0.3});
        QVERIFY(session->getModel(0).getSelected(R_ENTITY_GROUP_SURFACE,0));
        // This regression isolates window identity and canvas interaction; the
        // separate PlanarEdit suite owns publication and rejection behavior.
        QObject::disconnect(secondCanvas,nullptr,secondWindow,nullptr);
        rectangle(*secondCanvas,{0,0},{1,1});
        QSignalSpy committed(secondCanvas,&PlanarCanvas::sketchCommitted);
        secondCanvas->findChild<QAction *>(QStringLiteral("planarApply"))->trigger();
        QCOMPARE(committed.count(),1);
        QVERIFY(!qvariant_cast<QPainterPath>(committed.first().first()).isEmpty());
    }

    void physicalAnnotationsCanBeHiddenWithoutChangingModel()
    {
        auto *session=Application::instance()->getSession();
        Model model=triangleFixture();
        RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
        for (uint i=0;i<force.size();++i)
        {
            auto &component=force.getComponent(i);
            component.add(0,component.getType()==R_VARIABLE_FORCE_Y ? 12 : 0);
            component.setEnabled(true);
        }
        model.getSurface(0).addBoundaryCondition(force);
        session->addModel(model);
        const auto stamp=session->modelCommandStamp(0);
        PlanarCanvas canvas(0); prepare(canvas);
        const QImage annotated=canvas.grab().toImage();
        canvas.setAnnotationsVisible(false);
        const QImage plain=canvas.grab().toImage();
        QVERIFY(annotated!=plain);
        canvas.setAnnotationsVisible(true);
        QCOMPARE(canvas.grab().toImage(),annotated);
        QCOMPARE(session->modelCommandStamp(0),stamp);
    }

    void actualMainWindowCanvasSelectionReplacesWholeModelWithoutTreeFeedback()
    {
        auto *application=Application::instance();
        auto *session=application->getSession();
        auto *main=application->getMainWindow();
        const bool wasVisible=main->isVisible(); const QSize previousSize=main->size();
        const auto restore=qScopeGuard([=] { main->resize(previousSize); if (!wasVisible) main->hide(); });
        main->resize(1280,900); main->show();
        session->addModel(manyLoadedEdgesFixture());
        session->setModelSelected(0,true);
        QCoreApplication::processEvents();
        QCOMPARE(session->getSelectedEntityIDs().size(),49);
        auto *tree=main->findChild<ModelTree *>(QStringLiteral("workspaceModelTree"));
        auto *conditions=main->findChild<BCManagerTree *>();
        auto *editor=main->findChild<BCTree *>();
        QVERIFY(tree); QVERIFY(conditions); QVERIFY(editor);
        const auto modelRows=tree->findItems(QStringLiteral("Whole model selection regression"),Qt::MatchExactly);
        QCOMPARE(modelRows.size(),1); QVERIFY(modelRows.first()->isSelected());
        auto *properties=main->findChild<QTabWidget *>(QStringLiteral("workspacePropertiesPages"));
        QVERIFY(properties);
        for (int i=0;i<properties->count();++i)
            if (properties->widget(i)->objectName()==QStringLiteral("boundaryConditionsTabScroll")) properties->setCurrentIndex(i);
        const auto forceRows=conditions->findItems(RBoundaryCondition::getName(R_BOUNDARY_CONDITION_FORCE),Qt::MatchExactly);
        QCOMPARE(forceRows.size(),1);
        conditions->setCurrentItem(forceRows.first(),0,QItemSelectionModel::ClearAndSelect);
        QSignalSpy scope(editor,&BCTree::scopeChanged);
        SubWindow *window=nullptr;
        for (auto *candidate : main->findChildren<SubWindow *>()) if (candidate->getModelID()==0) window=candidate;
        QVERIFY(window);
        auto *canvas=window->findChild<PlanarCanvas *>(); QVERIFY(canvas);
        canvas->setSelectionMode(PlanarCanvas::SelectionMode::Line);
        canvas->fitModel(); QCoreApplication::processEvents();
        const auto selectEdge=[&]
        {
            const uint edge=18;
            const auto &model=session->getModel(0);
            const QPointF a(model.getNode(edge).getX(),model.getNode(edge).getY());
            const QPointF b(model.getNode(edge+1).getX(),model.getNode(edge+1).getY());
            clickWorld(*canvas,(a+b)/2);
        };
        selectEdge(); QTest::qWait(10);
        QCOMPARE(session->getSelectedEntityIDs(),QList<SessionEntityID>({SessionEntityID(0,R_ENTITY_GROUP_LINE,18)}));
        QCOMPARE(tree->selectedItems().size(),1);
        QCOMPARE(tree->selectedItems().first()->text(0),QStringLiteral("Load segment boundary edge 19"));
        QVERIFY(!scope.isEmpty());
        QCOMPARE(scope.last().first().toString(),QStringLiteral("Load segment boundary edge 19"));
        session->setModelChanged(0); QTest::qWait(10);
        QCOMPARE(session->getSelectedEntityIDs(),QList<SessionEntityID>({SessionEntityID(0,R_ENTITY_GROUP_LINE,18)}));
        // Fit leaves at least 45 vertical pixels around the model, so this is
        // background even in a narrow viewport with square-cap edge hit areas.
        const QPointF blank=canvas->canvasRect().topLeft()+QPointF(16,16);
        QVERIFY(canvas->canvasRect().contains(blank));
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,blank.toPoint()); QTest::qWait(10);
        QVERIFY(session->getSelectedEntityIDs().isEmpty());
        QVERIFY(tree->selectedItems().isEmpty());
        QVERIFY(scope.last().first().toString().isEmpty());
        selectEdge(); QTest::qWait(10);
        QCOMPARE(session->getSelectedEntityIDs(),QList<SessionEntityID>({SessionEntityID(0,R_ENTITY_GROUP_LINE,18)}));
        QCOMPARE(scope.last().first().toString(),QStringLiteral("Load segment boundary edge 19"));
    }

    void mdiMeshRouteCommitsElementFamilyDraft_data()
    {
        QTest::addColumn<bool>("hole"); QTest::addColumn<int>("familyIndex"); QTest::addColumn<bool>("gmsh");
        QTest::newRow("TRI2-rectangle")<<false<<1<<false;
        QTest::newRow("TRI2-circular-opening")<<true<<1<<false;
        QTest::newRow("QUAD1-rectangle")<<false<<2<<false;
        QTest::newRow("QUAD1-circular-opening")<<true<<2<<false;
        QTest::newRow("Gmsh-TRI2-CAD-opening")<<true<<1<<true;
    }

    void mdiMeshRouteCommitsElementFamilyDraft()
    {
        QFETCH(bool,hole); QFETCH(int,familyIndex); QFETCH(bool,gmsh);
        if (gmsh && !PlanarGmsh::available()) QSKIP("Gmsh backend is unavailable in this build/environment");
        const bool quad=familyIndex==2;
        auto *application=Application::instance();
        auto *session=application->getSession();
        auto *main=application->getMainWindow();
        const bool wasVisible=main->isVisible(); const QSize previousSize=main->size();
        const auto restore=qScopeGuard([=] { main->resize(previousSize); if (!wasVisible) main->hide(); });
        main->resize(1280,900); main->show();
        Model model; model.setName(QStringLiteral("MDI element family sketch mesh"));
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        session->addModel(model);
        SubWindow *window=nullptr;
        for (auto *candidate : main->findChildren<SubWindow *>()) if (candidate->getModelID()==0) window=candidate;
        QVERIFY(window);
        auto *canvas=window->findChild<PlanarCanvas *>(); QVERIFY(canvas);
        QCoreApplication::processEvents();
        canvas->findChild<QAction *>(QStringLiteral("planarSnap"))->setChecked(false);
        rectangle(*canvas,{0,0},{1,0.6});
        if (hole)
        {
            canvas->setBooleanOperation(PlanarCanvas::BooleanOperation::Subtract);
            canvas->setTool(PlanarCanvas::Tool::Circle);
            clickWorld(*canvas,{0.5,0.3}); clickWorld(*canvas,{0.6,0.3});
        }
        const QPainterPath draft=canvas->sketchRegion(); QVERIFY(!draft.isEmpty());
        QCOMPARE(canvas->authoredCircleCuts().size(),hole ? size_t(1) : size_t(0));
        // Mouse positions are quantized to viewport pixels with snapping disabled.
        const QRectF drawnCircle = hole ? canvas->authoredCircleCuts().front() : QRectF();
        if (hole) QVERIFY(!draft.contains({0.5,0.3}));
        auto *meshRoute=main->findChild<QToolButton *>(QStringLiteral("workspaceMesh"));
        auto *generate=main->findChild<QToolButton *>(QStringLiteral("workspaceGeneratePlanarMesh"));
        QVERIFY(meshRoute); QVERIFY(generate);
        meshRoute->click(); QCoreApplication::processEvents();
        QVERIFY(generate->isEnabled()); generate->click();
        auto *size=window->findChild<QDoubleSpinBox *>(QStringLiteral("planarTargetEdgeLength"));
        auto *order=window->findChild<QComboBox *>(QStringLiteral("planarElementOrder"));
        QVERIFY(size); QVERIFY(order);
        size->setValue(0.05); order->setCurrentIndex(familyIndex);
        auto *backend=window->findChild<QComboBox *>(QStringLiteral("planarMeshBackend"));
        QVERIFY(backend); QCOMPARE(backend->isEnabled(),!quad);
        if (gmsh)
        {
            const int gmshIndex=backend->findData(int(PlanarRegion::Backend::Gmsh));
            QVERIFY(gmshIndex>=0); backend->setCurrentIndex(gmshIndex);
        }
        auto *dialog=qobject_cast<QDialog *>(size->window()); QVERIFY(dialog);
        auto *buttons=dialog->findChild<QDialogButtonBox *>(); QVERIFY(buttons);
        if (gmsh)
        {
            const QString screenshot=qEnvironmentVariable("RANGE_TEST_MESH_DIALOG_SCREENSHOT");
            if (!screenshot.isEmpty()) { QTest::qWait(25); QVERIFY(dialog->grab().save(screenshot)); }
        }
        QString rejected;
        QTimer warningDriver;
        connect(&warningDriver,&QTimer::timeout,this,[&] {
            if (auto *warning=qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            { rejected=warning->text(); warning->accept(); }
        });
        warningDriver.start(10);
        QTest::mouseClick(buttons->button(QDialogButtonBox::Ok),Qt::LeftButton);
        warningDriver.stop(); QVERIFY2(rejected.isEmpty(),qPrintable(rejected));
        QTest::qWait(10);
        QVERIFY(canvas->sketchRegion().isEmpty());
        QCOMPARE(session->getModel(0).getNSurfaces(),1u);
        QVERIFY(session->getModel(0).getVisible(R_ENTITY_GROUP_SURFACE,0));
        uint triangles=0,boundaries=0;
        const auto &mesh=session->getModel(0);
        for (uint i=0;i<mesh.getNElements();++i)
        {
            const auto &element=mesh.getElement(i);
            QVERIFY(element.getType()!=R_ELEMENT_TRI1);
            QVERIFY(element.getType()!=(quad ? R_ELEMENT_TRI2 : R_ELEMENT_QUAD1));
            QVERIFY(element.getType()!=(quad ? R_ELEMENT_TRUSS2 : R_ELEMENT_TRUSS1));
            if (element.getType()==(quad ? R_ELEMENT_QUAD1 : R_ELEMENT_TRI2))
            {
                ++triangles;
                QPointF center;
                const uint corners=quad ? 4 : 3;
                for (uint n=0;n<corners;++n) center+=QPointF(mesh.getNode(element.getNodeId(n)).getX(),mesh.getNode(element.getNodeId(n)).getY())/corners;
                QVERIFY(draft.contains(center));
            }
            if (element.getType()==(quad ? R_ELEMENT_TRUSS1 : R_ELEMENT_TRUSS2)) ++boundaries;
        }
        QVERIFY(triangles>0); QVERIFY(boundaries>0);
        uint cadCircles=0;
        for (uint g=0;g<mesh.getNLines();++g)
            if (mesh.getLine(g).hasCadCircle())
            {
                ++cadCircles;
                QVERIFY(std::abs(mesh.getLine(g).getCadCircleRadius()-drawnCircle.width()/2)<1e-12);
                const auto &center=mesh.getLine(g).getCadCircleCenter();
                QVERIFY(std::abs(center[0]-drawnCircle.center().x())<1e-12);
                QVERIFY(std::abs(center[1]-drawnCircle.center().y())<1e-12);
            }
        QCOMPARE(cadCircles,gmsh ? 1u : 0u);
    }
};

int runPlanarCanvasTests(int argc, char **argv)
{
    qRegisterMetaType<QPainterPath>();
    qRegisterMetaType<QList<uint>>();
    TestPlanarCanvas test; return QTest::qExec(&test,argc,argv);
}

#include "tst_planar_canvas.moc"
