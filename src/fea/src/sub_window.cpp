#include <QFileDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QGridLayout>
#include <QMenu>
#include <QPointer>
#include <QStackedWidget>
#include <QMessageBox>
#include <cmath>

#include "planar_canvas.h"
#include "planar_edit.h"
#include "planar_gmsh.h"
#include <QToolButton>
#include <QWidgetAction>

#include "sub_window.h"
#include "application.h"
#include "gl_display_properties_dialog.h"
#include "clipping_plane_widget.h"

SubWindow::SubWindow (uint modelID, QWidget *parent)
    : QMdiSubWindow(parent)
{
    R_LOG_TRACE_IN;
    this->modelID = modelID;
    this->createSubWindow();
    R_LOG_TRACE_OUT;
}

void SubWindow::createSubWindow()
{
    R_LOG_TRACE_IN;
    QString windowTitle = Application::instance()->getSession()->getModel(this->modelID).getName();
    this->setWindowTitle(windowTitle);
    this->setWindowIcon(QIcon(":/icons/logos/pixmaps/range-fea.svg"));

    QWidget *mainWidget = new QWidget(this);
    this->setWidget(mainWidget);

    QGridLayout *gridLayoutSubwindow = new QGridLayout(mainWidget);
    gridLayoutSubwindow->setContentsMargins(0,0,0,0);
    gridLayoutSubwindow->setSpacing(0);
    this->glWidget = new GLWidget(this->getModelID());
    this->viewports = new QStackedWidget(mainWidget);
    this->viewports->addWidget(this->glWidget);
    gridLayoutSubwindow->addWidget(this->viewports, 0, 0);

    int toolbarIconSize = 18;
    this->toolBar = new QToolBar(tr("Sub window toolbar"));
    this->toolBar->setObjectName("viewportToolBar");
    this->toolBar->setMovable(false);
    this->toolBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    this->toolBar->setIconSize(QSize(toolbarIconSize,toolbarIconSize));

    // Keep the camera controls with the spatial viewport.
    auto *viewControls = new QHBoxLayout;
    viewControls->setContentsMargins(0,0,0,0);
    gridLayoutSubwindow->addLayout(viewControls,1,0);
    this->viewToggle = new QToolButton(mainWidget);
    this->viewToggle->setObjectName("planarViewToggle");
    viewControls->addWidget(this->viewToggle);
    viewControls->addWidget(toolBar,1);
    connect(this->viewToggle,&QToolButton::clicked,this,[this] {
        this->preferSpatialView = !this->preferSpatialView;
        this->updateViewport();
    });

    QAction *actionResetO = new QAction(this);
    actionResetO->setText(tr("Fit"));
    actionResetO->setShortcut(QString("O"));
    actionResetO->setIcon(QIcon(":/icons/file/pixmaps/range-resetO.svg"));
    this->toolBar->addAction(actionResetO);
    QObject::connect(actionResetO,&QAction::triggered,this,&SubWindow::onResetO);

    QAction *actionResetX = new QAction(this);
    actionResetX->setText(tr("X"));
    actionResetX->setShortcut(QString("X"));
    actionResetX->setIcon(QIcon(":/icons/file/pixmaps/range-resetX.svg"));
    this->toolBar->addAction(actionResetX);
    QObject::connect(actionResetX,&QAction::triggered,this,&SubWindow::onResetX);

    QAction *actionResetY = new QAction(this);
    actionResetY->setText(tr("Y"));
    actionResetY->setShortcut(QString("Y"));
    actionResetY->setIcon(QIcon(":/icons/file/pixmaps/range-resetY.svg"));
    this->toolBar->addAction(actionResetY);
    QObject::connect(actionResetY,&QAction::triggered,this,&SubWindow::onResetY);

    QAction *actionResetZ = new QAction(this);
    actionResetZ->setText(tr("Z"));
    actionResetZ->setShortcut(QString("Z"));
    actionResetZ->setIcon(QIcon(":/icons/file/pixmaps/range-resetZ.svg"));
    this->toolBar->addAction(actionResetZ);
    QObject::connect(actionResetZ,&QAction::triggered,this,&SubWindow::onResetZ);

    this->toolBar->addSeparator();

    QAction *actionScreenshot = new QAction(this);
    actionScreenshot->setText(tr("Screenshot"));
    actionScreenshot->setObjectName("viewportScreenshot");
    actionScreenshot->setShortcut(QString("Ctrl+P"));
    actionScreenshot->setIcon(QIcon(":/icons/file/pixmaps/range-screenshot.svg"));
    this->toolBar->addAction(actionScreenshot);
    QObject::connect(actionScreenshot,&QAction::triggered,this,&SubWindow::onScreenshot);

    QAction *edges = this->toolBar->addAction(tr("Edges"));
    edges->setCheckable(true);
    edges->setChecked(this->glWidget->getGLDisplayProperties().getShowModelEdges());
    QObject::connect(edges, &QAction::toggled, this, &SubWindow::onShowModelEdgesToggled);

    QToolButton *displayButton = new QToolButton(this->toolBar);
    displayButton->setText(tr("Display"));
    displayButton->setPopupMode(QToolButton::InstantPopup);
    QMenu *displayMenu = new QMenu(displayButton);
    displayButton->setMenu(displayMenu);
    this->toolBar->addWidget(displayButton);

    QAction *themeDefault = displayMenu->addAction(tr("Use theme default"));
    QObject::connect(themeDefault, &QAction::triggered, this->glWidget, &GLWidget::useThemeDefaultAppearance);
    QAction *diagnostics = displayMenu->addAction(tr("Viewport diagnostics"));
    diagnostics->setCheckable(true);
    QObject::connect(diagnostics, &QAction::toggled, this, [this](bool enabled) {
        this->glWidget->setProperty("showViewportDiagnostics", enabled);
        this->glWidget->update();
    });

    QWidget* spacer = new QWidget();
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    this->toolBar->addWidget(spacer);

    QCheckBox *twoSidedFaceCheck = new QCheckBox(tr("Same face color"));
    twoSidedFaceCheck->setToolTip(tr("When checked, both sides of surface elements share the same color.\nWhen unchecked, the back side is shown in a different color."));
    twoSidedFaceCheck->setCheckState(this->glWidget->getTwoSidedFace() ? Qt::Checked : Qt::Unchecked);
    QWidgetAction *faceAction = new QWidgetAction(displayMenu);
    faceAction->setDefaultWidget(twoSidedFaceCheck);
    displayMenu->addAction(faceAction);

    QObject::connect(twoSidedFaceCheck,&QCheckBox::checkStateChanged,this,&SubWindow::onTwoSideFaceChanged);

    ClippingPlaneWidget *clippingPlaneWidget = new ClippingPlaneWidget;
    QWidgetAction *clippingAction = new QWidgetAction(displayMenu);
    clippingAction->setDefaultWidget(clippingPlaneWidget);
    displayMenu->addAction(clippingAction);

    QAction *actionPreferences = new QAction(this);
    actionPreferences->setText(tr("Display preferences."));
    actionPreferences->setIcon(QIcon(":/icons/application/pixmaps/range-display_preferences.svg"));
    displayMenu->addAction(actionPreferences);
    QObject::connect(actionPreferences,&QAction::triggered,this,&SubWindow::onPreferences);

    QObject::connect(Application::instance()->getSession(),
                     &Session::takeScreenShot,
                     this,
                     &SubWindow::onSessionScreenshot);
    QObject::connect(Application::instance()->getSession(),
                     &Session::takeScreenShotBlocking,
                     this,
                     &SubWindow::onSessionScreenshot,
                     Qt::BlockingQueuedConnection);

    QObject::connect(clippingPlaneWidget,
                     &ClippingPlaneWidget::changed,
                     this->glWidget,
                     &GLWidget::setClippingPlane);

    // Tooplbar icon size changed signal
    QObject::connect(Application::instance()->getApplicationSettings(),
                     &ApplicationSettings::toolbarIconSizeChanged,
                     this,
                     &SubWindow::onToolbarIconSizeChanged);
    this->refreshViewportKind();
    R_LOG_TRACE_OUT;
}

void SubWindow::createPlanarCanvas()
{
    this->canvas = new PlanarCanvas(this->modelID,this->viewports);
    this->canvas->setAnnotationsVisible(this->planarAnnotationsVisible);
    this->viewports->addWidget(this->canvas);
    connect(this->canvas,&PlanarCanvas::entityPicked,this,[this] { emit canvasEntityPicked(modelID); });
    connect(this->canvas,&PlanarCanvas::sketchCommitted,this,[this](const QPainterPath &region) {
        commitPlanarSketch(region);
    });
    connect(this->canvas,&PlanarCanvas::meshTargetPicked,this,[this](const QList<uint> &nodes) {
        QPointer<SubWindow> window(this);
        QString error;
        const bool selected = PlanarEdit::selectMeshTarget(*Application::instance()->getSession(),modelID,nodes,&error);
        if (!window) return;
        if (selected)
            emit canvasEntityPicked(modelID);
        else
            QMessageBox::warning(this,tr("Select mesh region"),error);
    });
}

void SubWindow::commitPlanarSketch(const QPainterPath &path, double edgeLength,
                                    PlanarRegion::ElementFamily family, PlanarRegion::Backend backend)
{
    QPointer<SubWindow> window(this);
    QString error;
    if (!PlanarEdit::appendSketch(*Application::instance()->getSession(),modelID,path,&error,edgeLength,family,backend,canvas->authoredCircleCuts()))
    {
        if (window) QMessageBox::warning(window,tr("Generate 2D mesh"),error);
        return;
    }
    if (!window) return;
    window->canvas->clearSketch();
    window->canvas->setTool(PlanarCanvas::Tool::Select);
    window->canvas->fitModel();
    emit window->canvasEntityPicked(window->getModelID());
}

void SubWindow::showPlanarMeshDialog()
{
    if (!planarGeometry)
    {
        QMessageBox::information(this,tr("Generate 2D mesh"),tr("This tool requires an XY surface or a new 2D sketch."));
        return;
    }
    preferSpatialView = false;
    setResultsWorkspace(false);
    canvas->findChild<QAction *>("planarMesh")->setChecked(true);
    const QPainterPath draft = canvas->sketchRegion();
    auto *session = Application::instance()->getSession();
    if (draft.isEmpty())
    {
        const Model &model = session->getModel(modelID);
        uint linear = 0, quadratic = 0, quads = 0;
        for (uint i = 0; i < model.getNElements(); ++i)
        {
            const auto type = model.getElement(i).getType();
            linear += type == R_ELEMENT_TRI1;
            quadratic += type == R_ELEMENT_TRI2;
            quads += type == R_ELEMENT_QUAD1;
        }
        QMessageBox::information(this,tr("Generate 2D mesh"),
            tr("Current mesh: %1 nodes, %2 three-node triangles, %3 six-node triangles, %4 four-node quadrilaterals.\n\n"
               "Draw a Rectangle, Circle or closed Polyline on the canvas. For an opening, select Subtract before drawing the circle. "
               "Leave the sketch on the canvas and choose Generate 2D mesh… to set the element size and family.")
                .arg(model.getNNodes()).arg(linear).arg(quadratic).arg(quads));
        return;
    }
    const auto stamp = session->modelCommandStamp(modelID);
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->setWindowTitle(tr("Generate 2D mesh"));
    auto *form = new QFormLayout(dialog);
    auto *size = new QDoubleSpinBox(dialog);
    size->setObjectName("planarTargetEdgeLength");
    size->setDecimals(9);
    size->setRange(1.e-9,1.e9);
    const QRectF bounds = draft.boundingRect();
    size->setValue(qMax(bounds.width(),bounds.height())/25.0);
    size->setSingleStep(qMax(1.e-9,size->value()/10));
    form->addRow(tr("Target edge length (m)"),size);
    auto *order = new QComboBox(dialog);
    order->setObjectName("planarElementOrder");
    order->addItem(tr("Three-node triangle (TRI1)"),int(PlanarRegion::ElementFamily::Tri1));
    order->addItem(tr("Six-node triangle (TRI2)"),int(PlanarRegion::ElementFamily::Tri2));
    order->addItem(tr("Four-node quadrilateral (QUAD1)"),int(PlanarRegion::ElementFamily::Quad1));
    form->addRow(tr("Element"),order);
    auto *backend = new QComboBox(dialog);
    backend->setObjectName("planarMeshBackend");
    backend->addItem(tr("Native"),int(PlanarRegion::Backend::Native));
    if (PlanarGmsh::available()) backend->addItem(tr("Gmsh"),int(PlanarRegion::Backend::Gmsh));
    else backend->setToolTip(tr("Gmsh requires the bundled SDK helper or a gmsh executable on PATH."));
    form->addRow(tr("Mesher"),backend);
    auto *description = new QLabel(dialog);
    description->setWordWrap(true);
    const auto updateFamily = [order,backend,description] {
        const bool quad = order->currentData().toInt()==int(PlanarRegion::ElementFamily::Quad1);
        if (quad) backend->setCurrentIndex(0);
        backend->setEnabled(!quad);
        description->setText(quad
            ? tr("All-quad subdivision of refined triangles. Shared edge midpoints preserve openings and boundary groups. Quads are typically smaller than the target edge length.")
            : tr("Conforming triangles with shared boundary nodes. Native uses short chords for curved boundaries; Gmsh can retain complete circular cuts drawn in this sketch."));
    };
    connect(order,qOverload<int>(&QComboBox::currentIndexChanged),dialog,updateFamily);
    updateFamily();
    form->addRow(description);
    form->addRow(new QLabel(tr("New surface: plane stress · thickness 1 mm"),dialog));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,dialog);
    form->addRow(buttons);
    connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    connect(dialog,&QDialog::accepted,this,[this,session,stamp,draft,size,order,backend] {
        if (session->modelCommandStamp(modelID) != stamp || canvas->sketchRegion() != draft)
        {
            QMessageBox::warning(this,tr("Generate 2D mesh"),tr("The model or sketch changed. Open the mesh settings again."));
            return;
        }
        commitPlanarSketch(draft,size->value(),PlanarRegion::ElementFamily(order->currentData().toInt()),
                           PlanarRegion::Backend(backend->currentData().toInt()));
    });
    dialog->open();
}

void SubWindow::refreshViewportKind()
{
    const Model &model = Application::instance()->getSession()->getModel(this->modelID);
    // The sketch editor writes in XY. A spatial shell or an inclined surface keeps its 3D view.
    bool xy = !model.getNVolumes() && (model.getNSurfaces() ||
        (!model.getNNodes() && model.getProblemTaskTree().getProblemTypeMask() == R_PROBLEM_STRESS));
    for (uint i=0; xy && i<model.getNNodes(); ++i)
        xy = std::abs(model.getNode(i).getZ()) <= 1.e-12;
    this->planarGeometry = xy;
    this->updateViewport();
}

void SubWindow::setResultsWorkspace(bool active)
{
    this->resultsWorkspace = active;
    this->updateViewport();
}

void SubWindow::setPlanarAnnotationsVisible(bool visible)
{
    this->planarAnnotationsVisible = visible;
    if (this->canvas) this->canvas->setAnnotationsVisible(visible);
}

void SubWindow::updateViewport()
{
    const bool xy = this->planarGeometry && !this->preferSpatialView;
    const bool showFields = this->resultsWorkspace &&
        Application::instance()->getSession()->getModel(this->modelID).getNVariables() > 0;
    const bool planar = xy && !showFields;
    this->glWidget->setPlanarResultView(xy && showFields,
        canvas ? canvas->includesHiddenGroups()
               : Application::instance()->getSession()->getModel(modelID).getVisibleEntityIDs(modelID).isEmpty());
    if (planar && !this->canvas)
        this->createPlanarCanvas();
    this->viewports->setCurrentWidget(planar ? static_cast<QWidget*>(canvas) : this->glWidget);
    this->viewToggle->setVisible(this->planarGeometry && !this->resultsWorkspace);
    this->viewToggle->setText(planar ? tr("Switch to 3D view") : tr("Switch to 2D canvas"));
    this->toolBar->setVisible(!planar);
}

uint SubWindow::getModelID() const
{
    R_LOG_TRACE;
    return this->modelID;
}

void SubWindow::setModelID(uint modelID)
{
    R_LOG_TRACE_IN;
    this->modelID = modelID;
    this->glWidget->setModelID(modelID);
    if (this->canvas) this->canvas->setModelID(modelID);
    R_LOG_TRACE_OUT;
}

GLWidget *SubWindow::getGlWidget() const
{
    R_LOG_TRACE;
    return this->glWidget;
}

void SubWindow::closeEvent(QCloseEvent *closeEvent)
{
    R_LOG_TRACE_IN;
    emit closed(this->getModelID());
    closeEvent->accept();
    R_LOG_TRACE_OUT;
}

void SubWindow::onResetO()
{
    R_LOG_TRACE_IN;
    this->glWidget->resetView(-35.0, 0.0, -158.0);
    R_LOG_TRACE_OUT;
}

void SubWindow::onResetX()
{
    R_LOG_TRACE_IN;
    this->glWidget->resetView(-90.0, 0.0, -90.0);
    R_LOG_TRACE_OUT;
}

void SubWindow::onResetY()
{
    R_LOG_TRACE_IN;
    this->glWidget->resetView(-90.0, 0.0, 180.0);
    R_LOG_TRACE_OUT;
}

void SubWindow::onResetZ()
{
    R_LOG_TRACE_IN;
    this->glWidget->resetView(0.0, 0.0, 0.0);
    R_LOG_TRACE_OUT;
}

void SubWindow::onScreenshot()
{
    R_LOG_TRACE_IN;
    this->onSessionScreenshot(this->getModelID(),QString());
    R_LOG_TRACE_OUT;
}

void SubWindow::onSessionScreenshot(uint modelID, const QString &fileName)
{
    R_LOG_TRACE_IN;
    if (modelID != this->getModelID())
    {
        R_LOG_TRACE_OUT;
        return;
    }

    if (this->canvas && this->viewports->currentWidget() == this->canvas)
        this->glWidget->saveScreenShot(this->canvas->grab(),fileName);
    else
        this->glWidget->takeScreenShot(fileName);
    R_LOG_TRACE_OUT;
}

void SubWindow::onShowModelEdgesToggled(bool checked)
{
    R_LOG_TRACE_IN;
    this->glWidget->getGLDisplayProperties().setShowModelEdges(checked);
    this->glWidget->getGLDisplayProperties().store();
    this->glWidget->update();
    R_LOG_TRACE_OUT;
}

void SubWindow::onShowErrorsToggled(bool checked)
{
    R_LOG_TRACE_IN;
    this->glWidget->getGLDisplayProperties().setShowErrors(checked);
    this->glWidget->getGLDisplayProperties().store();
    this->glWidget->update();
    R_LOG_TRACE_OUT;
}

void SubWindow::onTwoSideFaceChanged(Qt::CheckState state)
{
    R_LOG_TRACE_IN;
    this->glWidget->setTwoSidedFace(state == Qt::Checked);
    R_LOG_TRACE_OUT;
}

void SubWindow::onPreferences()
{
    R_LOG_TRACE_IN;
    GLDisplayPropertiesDialog preferencesDialog(this->glWidget,Application::instance()->getMainWindow());
    if (preferencesDialog.exec() == QDialog::Accepted)
    {
        this->glWidget->update();
    }
    R_LOG_TRACE_OUT;
}

void SubWindow::onToolbarIconSizeChanged(int toolbarIconSize)
{
    R_LOG_TRACE_IN;
    const int compactSize = qMin(toolbarIconSize, 20);
    this->toolBar->setIconSize(QSize(compactSize,compactSize));
    R_LOG_TRACE_OUT;
}
