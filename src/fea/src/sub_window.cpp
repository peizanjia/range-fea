#include <QFileDialog>
#include <QGridLayout>
#include <QMenu>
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
//    QSurfaceFormat format;
//    format.setDepthBufferSize(24);
//    format.setStencilBufferSize(8);
//    format.setVersion(3, 2);
//    format.setProfile(QSurfaceFormat::CoreProfile);
//    this->glWidget->setFormat(format);
    gridLayoutSubwindow->addWidget(this->glWidget, 0, 0, 1, 1);

    int toolbarIconSize = 18;
    this->toolBar = new QToolBar(tr("Sub window toolbar"));
    this->toolBar->setObjectName("viewportToolBar");
    this->toolBar->setMovable(false);
    this->toolBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    this->toolBar->setIconSize(QSize(toolbarIconSize,toolbarIconSize));

    gridLayoutSubwindow->addWidget(toolBar, 1, 0, 1, 1);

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
    R_LOG_TRACE_OUT;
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
