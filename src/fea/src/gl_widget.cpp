#include <QApplication>
#include <QFileDialog>
#include <QToolTip>
#include <algorithm>
#include <QFileInfo>
#include <QEvent>
#include <QMatrix4x4>
#include <QPainter>
#include <QSet>
#include <QGuiApplication>
//#include <QDesktopWidget>
#include <QScreen>
#include <QScopeGuard>

#include <rbl_stop_watch.h>
#include <rml_display_range.h>

#include "gl_texture.h"
#include "gl_widget.h"
#include <cmath>
#include <limits>
#include "gl_arrow.h"
#include "gl_axis.h"
#include "gl_dimension.h"
#include "gl_cut_plane.h"
#include "gl_grid.h"
#include "gl_line.h"
#include "gl_point.h"
#include "gl_rotation_sphere.h"
#include "gl_functions.h"
#include "gl_state_cache.h"
#include "pick_list.h"
#include "application.h"
#include "application_settings.h"
#include "bc_tree.h"
#include "bc_manager_tree.h"

#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE  0x809D
#endif

const GLsizei GLWidget::lAxisWpWidth = 72;
const GLsizei GLWidget::lAxisWpHeight = 72;

// ---------------------------------------------------------------------------
// Matrix conversion helpers (file-scope, not exposed in the header).
// OpenGL matrices are stored column-major: element at (row r, col c) is at
// index c*4+r.  QMatrix4x4::constData() returns the same column-major layout.
// ---------------------------------------------------------------------------

// Build a QMatrix4x4 from a column-major GL double[16] array.
static QMatrix4x4 matrixFromGL(const double m[16])
{
    // QMatrix4x4(m11,m12,...) constructor takes values in ROW-major order.
    return QMatrix4x4(float(m[0]), float(m[4]), float(m[8]),  float(m[12]),
                      float(m[1]), float(m[5]), float(m[9]),  float(m[13]),
                      float(m[2]), float(m[6]), float(m[10]), float(m[14]),
                      float(m[3]), float(m[7]), float(m[11]), float(m[15]));
}

// Write a QMatrix4x4 into a column-major GL double[16] array.
static void matrixToGL(const QMatrix4x4 &m, double out[16])
{
    // constData() returns data in column-major order — direct assignment.
    const float *d = m.constData();
    for (int i = 0; i < 16; i++)
    {
        out[i] = double(d[i]);
    }
}

GLWidget::GLWidget(uint modelID, QWidget *parent)
    : QOpenGLWidget(parent),
      modelID(modelID),
      drx(0.0),
      dry(0.0),
      dtx(0.0),
      dty(0.0),
      dtz(0.0),
      dscale(0.0),
      mscale(1.0),
      scale(1.0),
      drawStreamLinePosition(false),
      drawScaleOrigin(false),
      drawRotationOrigin(false),
      drawLocalDirections(false),
      drawCutPlane(false),
      drawMoveNodes(false),
      useGlVoidModelList(false),
      clippingPlaneEnabled(false),
      clippingPlaneDistance(0.5),
      showRotationSphere(false),
      twoSidedFace(false),
      lightsNeedUpdate(true),
      cachedNLights(0),
      currentGLColor(Qt::white),
      themeDefaultAppearance(false)
{
    // Initialise projMatrix to identity (column-major).
    for (int i = 0; i < 16; i++) this->projMatrix[i] = (i % 5 == 0) ? 1.0 : 0.0;
    R_LOG_TRACE_IN;
    this->desktopDevicePixelRatio = Application::instance()->getMainWindow()->devicePixelRatio();

    if (auto *editor = Application::instance()->getMainWindow()->findChild<BCTree *>())
    {
        this->annotatedCondition = editor->annotationCondition();
        connect(editor,&BCTree::localDirectionsChanged,this,[this](uint modelID, const QList<RLocalDirection> &directions) {
            if (modelID == this->modelID) this->onBeginDrawLocalDirections(directions);
        });
        connect(editor,&BCTree::annotationsChanged,this,[this](RBoundaryConditionType type) {
            this->annotatedCondition = type;
            this->update();
        });
    }

    this->setFocusPolicy(Qt::StrongFocus);
    this->setAutoFillBackground(false);

    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(2, 1);
    format.setProfile(QSurfaceFormat::NoProfile);
    this->setFormat(format);

    QString displayPropertiesFileName(Application::instance()->getSession()->getModel(this->modelID).buildDataFileName(RGLDisplayProperties::getDefaultFileExtension(true)));

    const bool hasSavedAppearance = QFileInfo::exists(displayPropertiesFileName);
    this->displayProperties.load(displayPropertiesFileName);
    if (!hasSavedAppearance)
        this->useThemeDefaultAppearance();

    QObject::connect(Application::instance()->getSession(),&Session::entityVisibilityChanged,this,&GLWidget::onEntityVisibilityChanged);
    QObject::connect(Application::instance()->getSession(),&Session::displayPropertiesChanged,this,&GLWidget::onDisplayPropertiesChanged);
    this->connect(Application::instance()->getSession(),
                  SIGNAL(variableDataChanged(uint,RVariableType)),
                  SLOT(onVariableDataChanged(uint,RVariableType)));
    this->connect(Application::instance()->getSession(),
                  SIGNAL(variableDataChanged(SessionEntityID,RVariableType)),
                  SLOT(onVariableDataChanged(SessionEntityID,RVariableType)));
    QObject::connect(Application::instance()->getSession(),&Session::modelChanged,this,&GLWidget::onModelChanged);
    QObject::connect(Application::instance()->getSession(),&Session::resultsChanged,this,&GLWidget::onResultsChanged);
    QObject::connect(Application::instance()->getSession(), &Session::documentRevisionChanged, this,
        [this](const QString &documentId, quint64) {
            if (Application::instance()->getSession()->modelCommandStamp(this->modelID).first == documentId)
                this->update();
        });
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawStreamLinePosition,this,&GLWidget::onBeginDrawStreamLinePosition);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawStreamLinePosition,this,&GLWidget::onEndDrawStreamLinePosition);
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawScaleOrigin,this,&GLWidget::onBeginDrawScaleOrigin);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawScaleOrigin,this,&GLWidget::onEndDrawScaleOrigin);
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawRotationOrigin,this,&GLWidget::onBeginDrawRotationOrigin);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawRotationOrigin,this,&GLWidget::onEndDrawRotationOrigin);
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawLocalDirections,this,&GLWidget::onBeginDrawLocalDirections);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawLocalDirections,this,&GLWidget::onEndDrawLocalDirections);
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawCutPlane,this,&GLWidget::onBeginDrawCutPlane);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawCutPlane,this,&GLWidget::onEndDrawCutPlane);
    QObject::connect(Application::instance()->getSession(),&Session::beginDrawMoveNodes,this,&GLWidget::onBeginDrawMoveNodes);
    QObject::connect(Application::instance()->getSession(),&Session::endDrawMoveNodes,this,&GLWidget::onEndDrawMoveNodes);
    QObject::connect(Application::instance()->getSession()->getDrawEngine(),&DrawEngine::objectAdded,this,&GLWidget::onDrawObjectAdded);
    QObject::connect(Application::instance()->getSession()->getDrawEngine(),&DrawEngine::objectRemoved,this,&GLWidget::onDrawObjectRemoved);
    QObject::connect(Application::instance()->getSession()->getDrawEngine(),&DrawEngine::objectChanged,this,&GLWidget::onDrawObjectChanged);
    R_LOG_TRACE_OUT;
}

uint GLWidget::getModelID() const
{
    R_LOG_TRACE;
    return this->modelID;
}

void GLWidget::setModelID(uint modelID)
{
    R_LOG_TRACE_IN;
    this->modelID = modelID;
    this->setStaticDisplacementMultiplier(std::nullopt);
    this->setModalDisplacementMultiplier(std::nullopt);
    R_LOG_TRACE_OUT;
}

QSize GLWidget::minimumSizeHint() const
{
    R_LOG_TRACE;
    return QSize(50, 50);
}

QSize GLWidget::sizeHint() const
{
    R_LOG_TRACE;
    return QSize(400, 400);
}

double GLWidget::getModalDisplacementMultiplier() const
{
    if (this->staticDisplacementMultiplier)
        return this->staticAnimationEndpoint.value_or(*this->staticDisplacementMultiplier);
    return this->modalDisplacementMultiplier.value_or(1.0);
}

uint GLWidget::displayDisplacementVariable(const Model &model, const REntityGroupData &group) const
{
    if (this->modalDisplacementMultiplier || this->staticDisplacementMultiplier)
    {
        const uint position = model.findVariable(R_VARIABLE_DISPLACEMENT);
        if (position < model.getNVariables()) return position;
    }
    return model.findVariablePositionByDisplayType(group, R_ENTITY_GROUP_VARIABLE_DISPLAY_DISPLACEMENT);
}

void GLWidget::setModalDisplacementMultiplier(std::optional<double> multiplier)
{
    if ((multiplier && !std::isfinite(*multiplier)) || multiplier == this->modalDisplacementMultiplier)
        return;
    this->modalDisplacementMultiplier = multiplier;
    this->glModelList.invalidateAll();
    this->glVoidModelList.invalidateAll();
    this->update();
}

namespace
{
template<class Operation>
void visitAnimationBuffers(GLModelList &list, GLModelList &base, Operation operation)
{
    for (uint i = 0; i < list.getNGlPointLists(); ++i)
        operation(list.getGlPointList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlPointLists() ? &base.getGlPointList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlLineLists(); ++i)
        operation(list.getGlLineList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlLineLists() ? &base.getGlLineList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlSurfaceLists(); ++i)
        operation(list.getGlSurfaceList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlSurfaceLists() ? &base.getGlSurfaceList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlVolumeLists(); ++i)
        operation(list.getGlVolumeList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlVolumeLists() ? &base.getGlVolumeList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlVectorFieldLists(); ++i)
        operation(list.getGlVectorFieldList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlVectorFieldLists() ? &base.getGlVectorFieldList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlScalarFieldLists(); ++i)
        operation(list.getGlScalarFieldList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlScalarFieldLists() ? &base.getGlScalarFieldList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlStreamLineLists(); ++i)
        operation(list.getGlStreamLineList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlStreamLineLists() ? &base.getGlStreamLineList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlCutLists(); ++i)
        operation(list.getGlCutList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlCutLists() ? &base.getGlCutList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
    for (uint i = 0; i < list.getNGlIsoLists(); ++i)
        operation(list.getGlIsoList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL),
            i < base.getNGlIsoLists() ? &base.getGlIsoList(i).getVBO(GL_ENTITY_LIST_ITEM_NORMAL) : nullptr);
}
}

void GLWidget::invalidateStaticAnimation()
{
    visitAnimationBuffers(this->glModelList, this->staticUndeformedList,
        [](GLVertexBuffer &buffer, const GLVertexBuffer *) { buffer.setDeformationInterpolation(nullptr, 1.0); });
    this->staticAnimationCacheReady = false;
    if (this->staticDisplacementMultiplier) this->glModelList.invalidateAll();
}

void GLWidget::pairStaticAnimationBuffers()
{
    visitAnimationBuffers(this->glModelList, this->staticUndeformedList,
        [this](GLVertexBuffer &buffer, const GLVertexBuffer *base) {
            buffer.setDeformationInterpolation(base, this->staticDisplacementMultiplier.value_or(1.0));
        });
}

void GLWidget::setStaticDisplacementMultiplier(std::optional<double> multiplier)
{
    if ((multiplier && (!std::isfinite(*multiplier) || *multiplier < 0.0 || *multiplier > 1000.0))
        || multiplier == this->staticDisplacementMultiplier) return;
    const bool enteringOrLeaving = multiplier.has_value() != this->staticDisplacementMultiplier.has_value();
    this->staticDisplacementMultiplier = multiplier;
    if (enteringOrLeaving)
    {
        this->invalidateStaticAnimation();
        this->glModelList.invalidateAll();
        this->glVoidModelList.invalidateAll();
        if (!multiplier && this->context() && !this->staticAnimationCacheReady)
        {
            this->makeCurrent();
            this->staticUndeformedList.clear();
            this->doneCurrent();
        }
    }
    this->update();
}

void GLWidget::setHighlightedPiezoPort(const QString &port)
{
    if (port == this->highlightedPiezoPort) return;
    this->highlightedPiezoPort = port;
    this->glModelList.invalidateAll();
    this->glVoidModelList.invalidateAll();
    this->update();
}

void GLWidget::refreshTheme()
{
    // Direct edits in Display preferences take precedence over theme following.
    if (this->themeDefaultAppearance
        && (this->displayProperties.getBgColor() != this->lastThemeBackground
            || this->displayProperties.getBgGradient()))
        this->themeDefaultAppearance = false;

    if (this->themeDefaultAppearance)
    {
        const bool dark = this->palette().color(QPalette::Window).lightness() < 128;
        this->lastThemeBackground = QColor(dark ? "#19232D" : "#F2F6F8");
        this->displayProperties.setBgColor(this->lastThemeBackground);
    }
    this->update();
}

void GLWidget::useThemeDefaultAppearance()
{
    this->themeDefaultAppearance = true;
    this->lastThemeBackground = this->displayProperties.getBgColor();
    this->displayProperties.setBgGradient(false);
    this->displayProperties.setDrawGlobalAxis(false);
    this->displayProperties.setDrawLocalAxis(true);
    this->displayProperties.setShowModelDimensions(false);
    this->refreshTheme();
}

void GLWidget::changeEvent(QEvent *event)
{
    QOpenGLWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        this->refreshTheme();
}

void GLWidget::setPlanarResultView(bool active, bool revealHidden)
{
    const bool reveal = active && revealHidden;
    if (this->revealPlanarGroups != reveal)
    {
        this->revealPlanarGroups = reveal;
        this->update();
    }
    if (this->planarResultView == active) return;
    this->planarResultView = active;
    if (active) this->resetView(0,0,0);
}

void GLWidget::initializeGL()
{
    if (!GLFunctions::hasCompatibilityFunctions())
    {
        RLogger::warning("The OpenGL context does not support the viewport's compatibility renderer.\n");
        return;
    }
    R_LOG_TRACE_IN;
    this->resetView(planarResultView ? 0.0 : -35.0, 0.0, planarResultView ? 0.0 : -158.0);

    RLogger::info("GL_VERSION  : %s\n", GLFunctions::contextFunctions().glGetString(GL_VERSION));
    RLogger::info("GL_RENDERER : %s\n", GLFunctions::contextFunctions().glGetString(GL_RENDERER));
    RLogger::info("GL_SHADING_LANGUAGE_VERSION: %s\n", GLFunctions::contextFunctions().glGetString(GL_SHADING_LANGUAGE_VERSION));

    // Load GLSL shader programs from Qt resources (require an active GL context).
    static const char *kMainVertPath = ":/shaders/main.vert";
    static const char *kMainFragPath = ":/shaders/main.frag";
    static const char *kFlatVertPath = ":/shaders/flat.vert";
    static const char *kFlatFragPath = ":/shaders/flat.frag";

    if (!this->mainShaderProgram.load(kMainVertPath, kMainFragPath))
    {
        RLogger::warning("GLWidget: failed to load main shader program ('%s' + '%s')\n",
                         kMainVertPath, kMainFragPath);
    }
    else
    {
        RLogger::info("GLWidget: main shader loaded OK\n");
    }
    if (!this->flatShaderProgram.load(kFlatVertPath, kFlatFragPath))
    {
        RLogger::warning("GLWidget: failed to load flat shader program ('%s' + '%s')\n",
                         kFlatVertPath, kFlatFragPath);
    }
    else
    {
        RLogger::info("GLWidget: flat shader loaded OK\n");
    }

    R_LOG_TRACE_OUT;
}

void GLWidget::resizeGL(int width, int height)
{
    if (!GLFunctions::hasCompatibilityFunctions()) return;
    R_LOG_TRACE_IN;
    GL_SAFE_CALL(GLFunctions::contextFunctions().glViewport(0, 0, GLsizei(width*this->desktopDevicePixelRatio), GLsizei(height*this->desktopDevicePixelRatio)));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_PROJECTION));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

    GLdouble winRatio = GLdouble(height)/GLdouble(width);
    GLdouble winScale = this->calculateViewDepth();

    GL_SAFE_CALL(GLFunctions::contextFunctions().glOrtho(-1.0, 1.0, -winRatio, winRatio, -winScale, winScale));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_MODELVIEW));
    R_LOG_TRACE_OUT;
}

void GLWidget::paintGL()
{
    if (!GLFunctions::hasCompatibilityFunctions()) return;
    R_LOG_TRACE_IN;
    this->qglClearColor(this->displayProperties.getBgColor());

    GL_SAFE_CALL(GLFunctions::contextFunctions().glPushMatrix());
    GL_SAFE_CALL(GLFunctions::contextFunctions().glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));

    // Set common GL state once per frame (reduces redundant state changes)
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_DEPTH_TEST));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glShadeModel(GL_SMOOTH));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_MULTISAMPLE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glDepthFunc(GL_LEQUAL));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_BLEND));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    // Initialize state cache once per frame (reads current GL state)
    GLStateCache::instance().initialize();

    if (this->displayProperties.getBgGradient())
    {
        this->drawBackgroundGradient();
    }

    this->drawModel();

    GL_SAFE_CALL(GLFunctions::contextFunctions().glPopMatrix());
    GL_SAFE_CALL(GLFunctions::contextFunctions().glFlush());

    QPainter painter(this);

    this->glTextRenderer.render(painter);
    this->glTextRenderer.clear();

    painter.setFont(QGuiApplication::font());

    const auto labelPalette = palette();
    painter.save();
    painter.setPen(labelPalette.color(QPalette::WindowText));
    painter.setBrush(labelPalette.color(QPalette::Window));
    for (const auto &label : this->boundaryLabels)
    {
        painter.drawRoundedRect(label.box,4,4);
        const auto metrics = painter.fontMetrics();
        auto baseline = label.box.top() + 4 + metrics.ascent();
        for (const auto &line : label.lines)
        {
            painter.drawText(QPointF(label.box.left()+6,baseline),line);
            baseline += metrics.height();
        }
    }
    painter.restore();
    this->boundaryLabels.clear();

    this->drawValueRanges(painter);
    this->drawMessageBox(painter,false);
    this->drawInfoBox(painter,false);

    painter.end();

    this->makeCurrent();
    R_LOG_TRACE_OUT;
}

void GLWidget::drawBackgroundGradient()
{
    R_LOG_TRACE_IN;

    // MAIN VIEWPORT
    GL_SAFE_CALL(GLFunctions::contextFunctions().glViewport(0, 0, GLsizei(this->width()*this->desktopDevicePixelRatio), GLsizei(this->height()*this->desktopDevicePixelRatio)));

    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_PROJECTION));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

    GL_SAFE_CALL(GLFunctions::contextFunctions().glOrtho(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0));

    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_MODELVIEW));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

    GL_SAFE_CALL(GLFunctions::contextFunctions().glClear(GL_DEPTH_BUFFER_BIT));

    GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_LIGHTING));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_LINE_SMOOTH));
    // Note: GL_BLEND, glBlendFunc, glShadeModel, glDepthFunc already set in paintGL()

    GLFunctions::begin(GL_TRIANGLE_FAN);

    this->qglColor(QColor(255,255,255,0));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glVertex3d( 1.0,  0.3, 0.0));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glVertex3d(-1.0,  0.3, 0.0));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glColor4f(1.0f,1.0f,1.0f,0.4f));
    this->qglColor(QColor(255,255,255,100));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glVertex3d(-1.0, -1.0, 0.0));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glVertex3d( 1.0, -1.0, 0.0));

    GLFunctions::end();
    R_LOG_TRACE_OUT;
}

void GLWidget::drawModel()
{
    R_LOG_TRACE_IN;
    // MAIN VIEWPORT
    GL_SAFE_CALL(GLFunctions::contextFunctions().glViewport(0, 0, GLsizei(this->width()*this->desktopDevicePixelRatio), GLsizei(this->height()*this->desktopDevicePixelRatio)));

    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_PROJECTION));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

    GLdouble winRatio = GLdouble(this->height())/GLdouble(this->width());
    GLdouble winScale = this->calculateViewDepth();

    GL_SAFE_CALL(GLFunctions::contextFunctions().glOrtho(-1.0, 1.0, -winRatio, winRatio, -winScale, winScale));

    // Cache the projection matrix CPU-side (same parameters as glOrtho above).
    {
        QMatrix4x4 pm;
        pm.ortho(-1.0f, 1.0f, float(-winRatio), float(winRatio), float(-winScale), float(winScale));
        matrixToGL(pm, this->projMatrix);
    }

    GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_MODELVIEW));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

    GL_SAFE_CALL(GLFunctions::contextFunctions().glClear(GL_DEPTH_BUFFER_BIT));

    // Only update lights when they change (cached lighting setup)
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_LIGHTING));
    if (this->lightsNeedUpdate || this->cachedNLights != this->displayProperties.getNLights())
    {
        RLogger::trace("Updating lights\n");
        // Disable all lights first if count changed
        if (this->cachedNLights != this->displayProperties.getNLights())
        {
            for (uint i=0;i<8;i++)
            {
                GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_LIGHT0 + i));
            }
        }
        for (uint i=0;i<this->displayProperties.getNLights();i++)
        {
            this->showLight(this->displayProperties.getLight(i));
        }
        GL_SAFE_CALL(GLFunctions::contextFunctions().glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1.0));
        GL_SAFE_CALL(GLFunctions::contextFunctions().glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE));
        GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_COLOR_MATERIAL));
        GL_SAFE_CALL(GLFunctions::contextFunctions().glMaterialf(GL_FRONT, GL_SHININESS, 1.0));
        this->cachedNLights = this->displayProperties.getNLights();
        this->lightsNeedUpdate = false;
    }

    RLogger::trace("Apply transformations\n");
    // applyTransformations() updates this->gMatrix CPU-side (no GL readback).
    this->applyTransformations();
    if (this->clippingPlaneEnabled)
    {
        // Set clip plane while modelview = identity so the plane equation is
        // specified directly in eye space.  glClipPlane transforms by M^{-T},
        // which is identity here, so the stored plane equals what we pass in.
        const GLdouble clippingPlane[4] = {
            0.0, 0.0, -1.0,
            -GLdouble(this->scale) + 2.0 * this->clippingPlaneDistance * GLdouble(this->scale)
        };
        GL_SAFE_CALL(GLFunctions::contextFunctions().glClipPlane(GL_CLIP_PLANE0, clippingPlane));
    }
    // Upload the updated accumulated matrix directly — no glMultMatrixd+glGetDoublev.
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadMatrixd(this->gMatrix));

    // Note: GL_BLEND, glBlendFunc, glShadeModel already set in paintGL()

    GL_SAFE_CALL(GLFunctions::contextFunctions().glHint(GL_POINT_SMOOTH_HINT,GL_DONT_CARE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glHint(GL_LINE_SMOOTH_HINT,GL_DONT_CARE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glHint(GL_POLYGON_SMOOTH_HINT,GL_FASTEST));

    if (this->displayProperties.getDrawGlobalAxis())
    {
        RLogger::trace("Draw main axis\n");
        // Draw main axis
        GLAxis gAxis(this,GL_AXIS_GLOBAL);
        gAxis.setSize(0.8f/this->scale);
        gAxis.paint();
    }

    if (this->showRotationSphere)
    {
        RLogger::trace("Draw rotation sphere\n");
        // Draw rotation sphere
        int lineColorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;
        this->qglColor(QColor(lineColorValue,lineColorValue,lineColorValue,255));

        RR3Vector p,d;
        this->calculatePickRay(QPoint(int(ceil(double(this->width())/2.0)),int(ceil(double(this->height())/2.0))),0.0,p,d,false);

        GLRotationSphere gRotationSphere(this,RR3Vector(p[0],p[1],p[2]),(0.5/double(this->scale)));
        gRotationSphere.paint();
    }

    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_DEPTH_TEST));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_NORMALIZE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_POINT_SMOOTH));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_LINE_SMOOTH));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_POLYGON_SMOOTH));

    // Set default point/line sizes for entity rendering (avoids per-entity state queries)
    GL_SAFE_CALL(GLFunctions::contextFunctions().glPointSize(10.0f));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLineWidth(1.0f));

    // Apply model scale
    GL_SAFE_CALL(GLFunctions::contextFunctions().glScaled(GLdouble(this->mscale),GLdouble(this->mscale),GLdouble(this->mscale)));

    if (this->clippingPlaneEnabled)
    {
        GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_CLIP_PLANE0));
    }

    // Bind the GLSL shader for model rendering and upload frame uniforms.
    // Full modelview = accumulated rotation/translation matrix × model scale.
    if (this->mainShaderProgram.isValid())
    {
        QMatrix4x4 mv = matrixFromGL(this->gMatrix);
        mv.scale(float(this->mscale));

        this->mainShaderProgram.bind();
        GLStateCache::instance().setShaderProgram(&this->mainShaderProgram);

        this->mainShaderProgram.setUniformMatrix4x4("uProjection", matrixFromGL(this->projMatrix));
        this->mainShaderProgram.setUniformMatrix4x4("uModelView", mv);

        // Upload light parameters — only enabled lights (matches original glEnable(GL_LIGHTi) behaviour).
        // Positions are uploaded as-is (camera-relative/eye-space) because the original glLightfv()
        // calls were made before glLoadMatrixd(gMatrix), i.e. with identity modelview.
        uint nUpload = 0;
        for (uint i = 0; i < this->displayProperties.getNLights(); i++)
        {
            const RGLLight &light = this->displayProperties.getLight(i);
            if (!light.getEnabled())
            {
                continue;
            }
            char buf[64];

            const RR3Vector &pos = light.getPosition();
            snprintf(buf, sizeof(buf), "uLights[%u].position", nUpload);
            this->mainShaderProgram.setUniformVector3D(buf, QVector3D(float(pos[0]), float(pos[1]), float(pos[2])));

            const QColor &amb = light.getAmbient();
            snprintf(buf, sizeof(buf), "uLights[%u].ambient", nUpload);
            this->mainShaderProgram.setUniformVector4D(buf, QVector4D(float(amb.redF()), float(amb.greenF()), float(amb.blueF()), float(amb.alphaF())));

            const QColor &dif = light.getDiffuse();
            snprintf(buf, sizeof(buf), "uLights[%u].diffuse", nUpload);
            this->mainShaderProgram.setUniformVector4D(buf, QVector4D(float(dif.redF()), float(dif.greenF()), float(dif.blueF()), float(dif.alphaF())));

            nUpload++;
        }
        this->mainShaderProgram.setUniformInt("uNumLights", int(nUpload));

        this->mainShaderProgram.setUniformBool("uUseLighting", true);
        this->mainShaderProgram.setUniformBool("uUseTexture", false);
        this->mainShaderProgram.setUniformBool("uTwoSided", false);
        this->mainShaderProgram.setUniformInt("uColorMap", 0);
    }

    if (Application::instance()->getSession()->getModel(this->getModelID()).glDrawTrylock())
    {
        RLogger::trace("Draw model\n");

        RStopWatch modelDrawStopWatch;
        modelDrawStopWatch.reset();

        GLTexture::FrameCache palettes;
        auto &model = Application::instance()->getSession()->getModel(this->getModelID());
        if (!this->useGlVoidModelList && this->staticDisplacementMultiplier && !this->staticAnimationCacheReady)
        {
            this->staticUndeformedList.invalidateAll();
            // Build the same renderer's two endpoints once. Curved edges, scalar
            // colors, visible groups and primitive ordering remain identical.
            // Hide these preparation passes; subsequent frames change a uniform.
            GL_SAFE_CALL(GLFunctions::contextFunctions().glPushAttrib(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
            GL_SAFE_CALL(GLFunctions::contextFunctions().glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE));
            this->staticAnimationEndpoint = 0.0;
            model.glDraw(this);
            this->staticAnimationEndpoint = 1.0;
            model.glDraw(this);
            this->staticAnimationEndpoint.reset();
            GL_SAFE_CALL(GLFunctions::contextFunctions().glPopAttrib());
            GL_SAFE_CALL(GLFunctions::contextFunctions().glClear(GL_DEPTH_BUFFER_BIT));
            this->staticAnimationCacheReady = true;
        }
        if (!this->useGlVoidModelList && this->staticDisplacementMultiplier) this->pairStaticAnimationBuffers();
        // Draw model
        model.glDraw(this);
        // Draw picked elements
        Application::instance()->getSession()->getModel(this->getModelID()).glDraw(this,Application::instance()->getSession()->getPickList().getItems(this->getModelID()));
        // Unlock drawing lock
        Application::instance()->getSession()->getModel(this->getModelID()).glDrawUnlock();

        this->modelDrawTime = modelDrawStopWatch.getMiliSeconds();
    }

    if (this->clippingPlaneEnabled)
    {
        GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_CLIP_PLANE0));
    }

    // Draw draw-engine objects (shader must still be bound for VBO normal/lighting to work)
    RLogger::trace("Draw engine objects\n");
    const DrawEngine *pDrawEngine = Application::instance()->getSession()->getDrawEngine();
    for (uint i=0;i<pDrawEngine->getNObjects();i++)
    {
        pDrawEngine->getObject(i)->glDraw(this);
    }

    // Release shader — draw-engine objects above need it, everything below uses fixed-function.
    if (this->mainShaderProgram.isValid())
    {
        this->mainShaderProgram.release();
        GLStateCache::instance().setShaderProgram(nullptr);
    }

    this->drawBoundaryConditionAnnotations();

    // Draw local directions
    if (this->drawLocalDirections)
    {
        RLogger::trace("Draw local directions\n");

        int lineColorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;
        this->qglColor(QColor(lineColorValue,lineColorValue,lineColorValue,255));

        foreach (const RLocalDirection &localDirection, this->localDirections)
        {
            RR3Vector direction(localDirection.getDirection());
            direction *= 1.0/double(this->scale);
            GLArrow localRotationArrow(this,localDirection.getPosition(),direction,true,false,GLDimension::arrowScale/double(this->mscale));
            localRotationArrow.paint();
        }
    }

    // Draw model dimensions
    if (this->displayProperties.getShowModelDimensions())
    {
        RLogger::trace("Draw model dimensions\n");

        double xMin=0.0,xMax=0.0,yMin=0.0,yMax=0.0,zMin=0.0,zMax=0.0;
        Application::instance()->getSession()->getModel(this->getModelID()).findNodeLimits(xMin,xMax,yMin,yMax,zMin,zMax);
        int lineColorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;
        this->qglColor(QColor(lineColorValue,lineColorValue,lineColorValue,100));

        GLDimension gDimension(this,1.0/double(this->scale),xMin,xMax,yMin,yMax,zMin,zMax);
        gDimension.paint();
    }

    // Draw grid
    if (this->planarResultView || this->displayProperties.getShowModelGrid())
    {
        RLogger::trace("Draw main grid\n");

        RLimitBox modelLimitBox = Application::instance()->getSession()->getModel(this->getModelID()).findNodeLimits();
        RLimitBox drawLimitBox;

        if (Application::instance()->getSession()->getDrawEngine()->findLimits(drawLimitBox))
        {
            modelLimitBox.merge(drawLimitBox);
        }

        int lineColorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;
        this->qglColor(QColor(lineColorValue,lineColorValue,lineColorValue,100));

        GLGrid gGrid(this,1.0/double(this->scale),modelLimitBox, this->planarResultView);
        gGrid.paint();
    }

    // Draw nodes to move
    if (this->drawMoveNodes)
    {
        RLogger::trace("Draw nodes to move\n");
        for (QMap<SessionNodeID,RR3Vector>::const_iterator it = this->nodesToMove.constBegin();
             it != this->nodesToMove.constEnd();
             ++it)
        {
            if (this->getModelID() != it.key().getMid())
            {
                continue;
            }
            this->qglColor(Qt::red);
            GLLine gLine(this,Application::instance()->getSession()->getModel(this->getModelID()).getNode(it.key().getNid()).toVector(),it.value(),3.0);
            gLine.paint();
            GLPoint gPoint(this,it.value(),8.0);
            gPoint.paint();
        }
    }

    // Draw stream line position
    if (this->drawStreamLinePosition && this->streamLinePosition != RR3Vector(0.0,0.0,0.0))
    {
        RLogger::trace("Draw stream line position\n");
        GLFunctions::contextFunctions().glPushMatrix();

        GLFunctions::contextFunctions().glTranslated(this->streamLinePosition[0],this->streamLinePosition[1],this->streamLinePosition[2]);

        GLAxis gAxis(this,GL_AXIS_POSITION,tr("Stream line"));
        gAxis.setSize(0.8f);
        gAxis.paint();

        GLFunctions::contextFunctions().glPopMatrix();
    }

    // Draw geometry scale origin
    if (this->drawScaleOrigin && this->scaleOrigin != RR3Vector(0.0,0.0,0.0))
    {
        RLogger::trace("Draw geometry scale origin\n");
        GLFunctions::contextFunctions().glPushMatrix();

        GLFunctions::contextFunctions().glTranslated(this->scaleOrigin[0],this->scaleOrigin[1],this->scaleOrigin[2]);

        GLAxis gAxis(this,GL_AXIS_POSITION,tr("Scale"));
        gAxis.setSize(0.8f);
        gAxis.paint();

        GLFunctions::contextFunctions().glPopMatrix();
    }

    // Draw geometry rotation origin
    if (this->drawRotationOrigin && this->rotationOrigin != RR3Vector(0.0,0.0,0.0))
    {
        RLogger::trace("Draw geometry rotation origin\n");
        GLFunctions::contextFunctions().glPushMatrix();

        GLFunctions::contextFunctions().glTranslated(this->rotationOrigin[0],this->rotationOrigin[1],this->rotationOrigin[2]);

        GLAxis gAxis(this,GL_AXIS_POSITION,tr("Rotation"));
        gAxis.setSize(0.8f);
        gAxis.paint();

        GLFunctions::contextFunctions().glPopMatrix();
    }

    // Draw cut plane.
    if (this->drawCutPlane)
    {
        RLogger::trace("Draw cut plane\n");
        GLCutPlane glCutPlane(this,this->cutPlane);
        glCutPlane.setSize(1.2f/this->mscale);
        glCutPlane.paint();
    }

    // Restore original scale.
    RLogger::trace("Restore scale\n");
    double invMscale = 1.0/double(this->mscale);
    GL_SAFE_CALL(GLFunctions::contextFunctions().glScaled(invMscale,invMscale,invMscale));

    if (this->displayProperties.getDrawLocalAxis())
    {
        RLogger::trace("Draw local axis\n");
        // LOWER-LEFT CORNER VIEWPORT
        GL_SAFE_CALL(GLFunctions::contextFunctions().glViewport (0,0,GLWidget::lAxisWpWidth*this->desktopDevicePixelRatio,GLWidget::lAxisWpHeight*this->desktopDevicePixelRatio));

        GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_PROJECTION));
        GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadIdentity());

        GL_SAFE_CALL(GLFunctions::contextFunctions().glOrtho(-1.0, 1.0, -1.0, 1.0, -winScale, winScale));

        GL_SAFE_CALL(GLFunctions::contextFunctions().glMatrixMode(GL_MODELVIEW));

        GL_SAFE_CALL(GLFunctions::contextFunctions().glClear(GL_DEPTH_BUFFER_BIT));

        // Update lMatrix CPU-side (same rotation increments, no translation).
        {
            QMatrix4x4 lDelta;
            if (this->drx != 0.0f)
                lDelta.rotate(this->drx, 1.0f, 0.0f, 0.0f);
            if (this->dry != 0.0f)
                lDelta.rotate(this->dry, 0.0f, 1.0f, 0.0f);
            QMatrix4x4 lNew = lDelta * matrixFromGL(this->lMatrix);
            matrixToGL(lNew, this->lMatrix);
        }
        // Upload directly — no glLoadIdentity+glRotatef+glMultMatrixd+glGetDoublev.
        GL_SAFE_CALL(GLFunctions::contextFunctions().glLoadMatrixd(this->lMatrix));

        // Draw local axis.
        GLAxis lAxis(this,GL_AXIS_LOCAL);
        lAxis.setSize(0.7f);
        lAxis.paint();
    }

    this->dtx = this->dty = this->dtz = 0.0;
    this->drx = this->dry = 0.0;
    this->dscale = 0.0;
    R_LOG_TRACE_OUT;
} // drawModel()

void GLWidget::drawBoundaryConditionAnnotations()
{
    if (this->annotatedCondition == R_BOUNDARY_CONDITION_NONE) return;
    const Session &session = *Application::instance()->getSession();
    const Model &model = session.getModel(this->modelID);
    const auto type = this->annotatedCondition;
    const bool support = type == R_BOUNDARY_CONDITION_DISPLACEMENT
        || type == R_BOUNDARY_CONDITION_DISPLACEMENT_NORMAL
        || type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER
        || type == R_BOUNDARY_CONDITION_ROTATION;
    const bool force = type == R_BOUNDARY_CONDITION_FORCE || type == R_BOUNDARY_CONDITION_FORCE_UNIT_AREA;
    // Other physics remain editable, but are not represented as mechanical loads.
    if (!support && !force && type != R_BOUNDARY_CONDITION_PRESSURE && type != R_BOUNDARY_CONDITION_WEIGHT) return;

    const QColor color = support ? QColor("#35B8C9") : QColor("#F19A38");
    for (const auto &id : session.getSelectedEntityIDs())
    {
        if (id.getMid() != this->modelID
            || !BoundaryConditionSelection::isEligible(type,id.getType(),model.getProblemTaskTree().getProblemTypeMask())) continue;
        const uint groupID = model.getElementGroupID(id.getType(),id.getEid());
        if (groupID == RConstants::eod) continue;
        const auto *group = model.getElementGroupPtr(groupID);
        if (!group->getData().getVisible() || group->size() == 0 || !group->hasBoundaryCondition(type)) continue;
        const auto &condition = group->getBoundaryCondition(type);

        // Pick the element centre nearest the region's centre. Unlike a box
        // centre, this anchor lies on the selected region, including curved faces.
        RR3Vector centre;
        for (uint i=0; i<group->size(); ++i)
        {
            RR3Vector point;
            model.getElement(group->get(i)).findCenter(model.getNodes(),point[0],point[1],point[2]);
            for (uint axis=0; axis<3; ++axis) centre[axis] += point[axis];
        }
        centre *= 1.0 / double(group->size());
        RR3Vector anchor;
        double nearest = std::numeric_limits<double>::max();
        for (uint i=0; i<group->size(); ++i)
        {
            RR3Vector point;
            model.getElement(group->get(i)).findCenter(model.getNodes(),point[0],point[1],point[2]);
            const double distance = RR3Vector::findDistance(point,centre);
            if (distance < nearest) { nearest = distance; anchor = point; }
        }

        RR3Vector direction;
        QStringList values;
        bool timeDependent = false;
        for (uint i=0; i<condition.size(); ++i)
        {
            const auto &component = condition.getComponent(i);
            if (!component.getEnabled() || component.empty()) continue;
            const double value = component.getValue(0);
            timeDependent |= component.size() > 1;
            QString name = component.getName();
            switch (component.getType())
            {
                case R_VARIABLE_FORCE_X: case R_VARIABLE_FORCE_UNIT_AREA_X: case R_VARIABLE_DISPLACEMENT_X: name = "X"; break;
                case R_VARIABLE_FORCE_Y: case R_VARIABLE_FORCE_UNIT_AREA_Y: case R_VARIABLE_DISPLACEMENT_Y: name = "Y"; break;
                case R_VARIABLE_FORCE_Z: case R_VARIABLE_FORCE_UNIT_AREA_Z: case R_VARIABLE_DISPLACEMENT_Z: name = "Z"; break;
                default: break;
            }
            values.append(name + "=" + QLocale().toString(value,'g',4) + " " + component.getUnits());
            switch (component.getType())
            {
                case R_VARIABLE_FORCE_X: case R_VARIABLE_FORCE_UNIT_AREA_X: direction[0] = value; break;
                case R_VARIABLE_FORCE_Y: case R_VARIABLE_FORCE_UNIT_AREA_Y: direction[1] = value; break;
                case R_VARIABLE_FORCE_Z: case R_VARIABLE_FORCE_UNIT_AREA_Z: direction[2] = value; break;
                default: break;
            }
        }
        if (values.isEmpty()) continue;
        if (type == R_BOUNDARY_CONDITION_WEIGHT)
        {
            const uint massPosition = condition.findComponentPosition(R_VARIABLE_WEIGHT);
            RR3Vector gravity;
            bool configured = false;
            for (uint ec=0; ec<group->getNEnvironmentConditions(); ++ec)
            {
                const auto &environment = group->getEnvironmentCondition(ec);
                for (uint i=0; i<environment.size(); ++i)
                {
                    const auto &component = environment.getComponent(i);
                    if (!component.getEnabled() || component.empty()) continue;
                    int axis = -1;
                    switch (component.getType())
                    {
                        case R_VARIABLE_G_ACCELERATION_X: axis = 0; break;
                        case R_VARIABLE_G_ACCELERATION_Y: axis = 1; break;
                        case R_VARIABLE_G_ACCELERATION_Z: axis = 2; break;
                        default: break;
                    }
                    if (axis >= 0)
                    {
                        gravity[uint(axis)] = component.getValue(0);
                        configured = true;
                        timeDependent |= component.size() > 1;
                    }
                }
            }
            if (configured && massPosition != RConstants::eod)
            {
                direction = gravity;
                direction *= condition.getComponent(massPosition).getValue(0);
                values.append(tr("|F|=%1 N").arg(QLocale().toString(direction.length(),'g',4)));
            }
            else values.append(tr("gravity not configured on region"));
        }
        this->qglColor(color);
        GLPoint marker(this,anchor,support ? 12.0f : 8.0f);
        marker.paint();
        if (support)
        {
            // A three-axis cross distinguishes a support from a load anchor.
            const double radius = 0.012 / (double(this->scale) * double(this->mscale));
            for (uint axis=0; axis<3; ++axis)
            {
                RR3Vector start(anchor), end(anchor);
                start[axis] -= radius;
                end[axis] += radius;
                GLLine tick(this,start,end,2.0f);
                tick.paint();
            }
        }
        if (direction.length() > RConstants::eps)
        {
            direction.normalize();
            const double modelToView = double(this->scale) * double(this->mscale);
            direction *= 0.16 / modelToView;
            GLArrow arrow(this,anchor,direction,true,false,0.30);
            arrow.paint();
        }
        // Support markers identify constrained components; zero values are kept.
        QStringList lines;
        lines.append(group->getName() + " / " + RBoundaryCondition::getName(type)
            + (timeDependent ? tr(" (first sample)") : QString()));
        lines.append(values.join(", "));
        // Keep labels inside narrow viewports and offset them from the anchor.
        GLdouble matrix[16], x=0, y=0, z=0;
        GLint viewport[4];
        GL_SAFE_CALL(GLFunctions::contextFunctions().glGetDoublev(GL_MODELVIEW_MATRIX,matrix));
        GL_SAFE_CALL(GLFunctions::contextFunctions().glGetIntegerv(GL_VIEWPORT,viewport));
        this->project(anchor[0],anchor[1],anchor[2],matrix,this->projMatrix,viewport,&x,&y,&z);
        if (z < 0.0 || z > 1.0) continue;
        const QFont font = QGuiApplication::font();
        const QFontMetrics metrics(font);
        const int available = std::max(1,this->width()-28);
        for (QString &line : lines) line = metrics.elidedText(line,Qt::ElideRight,available);
        int textWidth = 0;
        for (const auto &line : lines) textWidth = std::max(textWidth,metrics.horizontalAdvance(line));
        const int boxWidth = textWidth + 12, boxHeight = metrics.height()*int(lines.size()) + 8;
        x = std::clamp(x+12.0,8.0,double(std::max(8,this->width()-boxWidth-8)));
        y = std::clamp(double(this->height())-y-boxHeight-6.0,8.0,double(std::max(8,this->height()-boxHeight-8)));
        this->boundaryLabels.append({QRectF(x,y,boxWidth,boxHeight),lines});
    }
}

void GLWidget::drawValueRanges(QPainter &painter)
{
    R_LOG_TRACE_IN;
    const Model &rModel = Application::instance()->getSession()->getModel(this->getModelID());
    uint nDisplayVariableRanges = 0;
    QSet<RVariableType> activeScalars;
    for (uint g = 0; g < rModel.getNEntityGroups(); ++g)
    {
        const auto &data = rModel.getEntityGroupPtr(g)->getData();
        if (!data.getVisible() && !this->revealsPlanarGroups()) continue;
        for (const auto &entry : data.getVariableData())
            if (entry.second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR) activeScalars.insert(entry.first);
    }

    for (uint i=0;i<rModel.getNVariables();i++)
    {
        const RVariable &rVariable = rModel.getVariable(i);

        if (rVariable.getVariableData().getDisplayValueRange()
            && activeScalars.contains(rVariable.getType()) && rVariable.getNValues() > 0
            && !rVariable.getVariableData().getValueRangeName().isEmpty()
            && std::isfinite(rVariable.getVariableData().getMinDisplayValue())
            && std::isfinite(rVariable.getVariableData().getMaxDisplayValue()))
        {
            std::vector<RR3Vector> pickedPositions;
            std::vector<double> pickedValues;

            const QVector<PickItem> &rPickItems = Application::instance()->getSession()->getPickList().getItems(this->getModelID());

            for (int j=0;j<rPickItems.size();j++)
            {
                QList<PickValue> vectorList = rModel.getPickedResultsValues(rPickItems[j]).values(rVariable.getType());

                for (int k=0;k<vectorList.size();k++)
                {
                    pickedPositions.push_back(vectorList.at(k).getPosition());
                    pickedValues.push_back(vectorList.at(k).getColorBarValue());
                }
            }

            this->drawValueRange(painter,
                                 ++nDisplayVariableRanges,
                                 rVariable.getVariableData().getMinDisplayValue(),
                                 rVariable.getVariableData().getMaxDisplayValue(),
                                 pickedPositions,
                                 pickedValues,
                                 rVariable.getVariableData().getValueRangeName(),
                                 rVariable.getName(),
                                 rVariable.getUnits());
        }
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::drawValueRange(QPainter &painter,
                              unsigned int rangeCount,
                              double lowerValue,
                              double upperValue,
                              std::vector<RR3Vector> pickedPositions,
                              std::vector<double> pickedValues,
                              const QString &valueRangeFile,
                              const QString &valueRangeName,
                              const QString &valueRangeUnits)
{
    R_LOG_TRACE_IN;
    const bool dark = this->displayProperties.getBgColor().lightness() < 128;
    const QColor textColor(dark ? "#E9F0F7" : "#182738");
    const QColor borderColor(dark ? "#374655" : "#DCE3E9");
    const QColor panelColor(dark ? "#202A36" : "#FFFFFF");
    const QColor secondaryColor(dark ? "#26323F" : "#F6F8FA");

    int offset = 10;
    int padding = 2;

    int rangeWidth = 150;
    int rangeHeight = qMin(360, this->height() - 2*offset);
    int rangeX = this->width() - (rangeWidth + offset) * int(rangeCount);
    int rangeY = offset;

    int fontHeight = painter.fontMetrics().height();
    int fontAscent = painter.fontMetrics().ascent();
    int fontDescent = painter.fontMetrics().descent();
    int fontPixelHeight = painter.fontInfo().pixelSize();
    int fontPixelAscent = qRound(fontAscent*double(fontPixelHeight)/double(fontHeight));
    int fontPixelDescent = qRound(fontDescent*double(fontPixelHeight)/double(fontHeight));

    int headerWidth = rangeWidth;
    int headerHeight = 2*(fontPixelHeight + padding) + padding;
    int headerX = rangeX;
    int headerY = rangeY;

    int footerWidth = rangeWidth;
    int footerHeight = 2*(fontPixelHeight + padding) + padding;
    int footerX = rangeX;
    int footerY = rangeY + rangeHeight - footerHeight;

    int imageWidth = 20;
    int imageHeight = rangeHeight - headerHeight - footerHeight - 4*padding;
    int imageX = rangeX + rangeWidth - padding - imageWidth;
    int imageY = rangeY + headerHeight + 2*padding;

    painter.setRenderHint(QPainter::Antialiasing);

    // Outer box
    painter.setPen(borderColor);
    painter.drawRect(rangeX,rangeY,rangeWidth,rangeHeight);
    painter.fillRect(rangeX,rangeY,rangeWidth,rangeHeight,panelColor);

    // Image
    QTransform t;
    t.rotate(-90.0);
    painter.drawImage(QRect(imageX,imageY,imageWidth,imageHeight),QImage(valueRangeFile).transformed(t));

    // Image box
    painter.setPen(borderColor);
    painter.drawRect(imageX,imageY,imageWidth,imageHeight);

    // Header box
    QLinearGradient headerGradient(headerX,headerY,headerX,headerY+headerHeight);
    headerGradient.setColorAt(0, secondaryColor);
    headerGradient.setColorAt(1, secondaryColor);
    painter.fillRect(headerX,headerY,headerWidth,headerHeight,headerGradient);

    painter.setPen(textColor);
    painter.drawText(headerX+padding,headerY+fontPixelAscent+padding,
                     painter.fontMetrics().elidedText(valueRangeName, Qt::ElideRight, headerWidth-2*padding));
    painter.drawText(headerX+padding,headerY+fontPixelAscent+padding+fontPixelHeight+padding,tr("Units")+ ": [" + QString(valueRangeUnits) + "]");

    painter.setPen(borderColor);
    painter.drawRect(headerX,headerY,headerWidth,headerHeight);

    // Footer box
    QLinearGradient footerGradient(footerX,footerY,footerX,footerY+footerHeight);
    footerGradient.setColorAt(0, secondaryColor);
    footerGradient.setColorAt(1, secondaryColor);
    painter.fillRect(footerX,footerY,footerWidth,footerHeight, footerGradient);

    const Model &rModel = Application::instance()->getSession()->getModel(this->getModelID());

    QString recordNumberStr;
    QString recordValueStr;
    if (rModel.getTimeSolver().getEnabled())
    {
        recordNumberStr = tr("Time-step") + ": " + QLocale().toString(rModel.getTimeSolver().getCurrentTimeStep()+1);
        recordValueStr = tr("Time") + ": " + QLocale().toString(rModel.getTimeSolver().getComputedTime(),'e',3) + " [" + RVariable::getUnits(R_VARIABLE_TIME) + "]";
    }
    else
    {
        if (rModel.getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_STRESS_MODAL)
        {
            recordNumberStr = tr("Mode") + ": " + QLocale().toString(rModel.getProblemSetup().getModalSetup().getMode()+1);
            recordValueStr = tr("Freq.") + ": " + QLocale().toString(rModel.getProblemSetup().getModalSetup().getFrequency(),'e',3) + " [" + RVariable::getUnits(R_VARIABLE_FREQUENCY) + "]";
        }
        else
        {
            recordNumberStr = tr("Steady state");
            recordValueStr = "----------------------";
        }
    }

    painter.setPen(textColor);
    painter.drawText(footerX+padding,footerY+fontPixelAscent+padding,recordNumberStr);
    painter.drawText(footerX+padding,footerY+fontPixelAscent+padding+fontPixelHeight+padding,recordValueStr);

    painter.setPen(borderColor);
    painter.drawRect(footerX,footerY,footerWidth,footerHeight);

    // Min max values
    painter.setPen(textColor);
    painter.drawText(rangeX+padding,imageY+fontPixelAscent,QLocale().toString(upperValue, 'g', 5));
    painter.drawText(rangeX+padding,imageY+imageHeight-fontPixelDescent,QLocale().toString(lowerValue, 'g', 5));
    if (imageHeight >= 8 * fontPixelHeight && lowerValue < upperValue)
    {
        for (const double fraction : {0.25, 0.5, 0.75})
        {
            const auto value = (1.0 - fraction) * lowerValue + fraction * upperValue;
            const int y = imageY + imageHeight - qRound(imageHeight * fraction);
            painter.drawLine(imageX-4, y, imageX, y);
            painter.drawText(rangeX+padding, y + (fontPixelAscent-fontPixelDescent)/2,
                             QLocale().toString(value, 'g', 5));
        }
    }

    // Picked values
    for (uint i=0;i<pickedValues.size();i++)
    {
        if (!std::isfinite(pickedValues[i]))
        {
            continue;
        }
        const double fraction = RDisplayRange::normalize(pickedValues[i],lowerValue,upperValue);
        int pickedWidth = imageWidth;
        int pickedX = imageX - pickedWidth;
        int pickedY = imageY + imageHeight - qRound(double(imageHeight)*fraction);

        painter.setPen(borderColor);
        painter.drawLine(pickedX,pickedY,pickedX+pickedWidth,pickedY);
        QPoint pickPosition;
        this->convertModelToScreen(pickedPositions[i],pickPosition);
        painter.drawLine(pickedX,pickedY,pickPosition.x(),pickPosition.y());

        painter.setPen(QColor(200,0,0,255));
        painter.drawText(rangeX+padding,
                         pickedY-fontPixelDescent+qRound(double(fontPixelHeight)*fraction),
                         QLocale().toString(pickedValues[i], 'g', 5));
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::drawMessageBox(QPainter &painter, bool drawBox)
{
    R_LOG_TRACE_IN;
    painter.setFont(QGuiApplication::font());

    const Model &rModel = Application::instance()->getSession()->getModel(this->getModelID());

    QList<QString> messages;

    if (this->property("showViewportDiagnostics").toBool())
    {
        messages.push_back(rModel.getDescription().isEmpty() ? rModel.getName()
            : rModel.getName() + " (" + rModel.getDescription() + ")");
    }

    if (rModel.hasStaleResults())
        messages.push_back(tr("W: Displayed results precede model input changes."));
    else if (rModel.hasUnverifiedResults())
        messages.push_back(tr("Loaded results: input association unverified."));
    const auto &modal = rModel.getProblemSetup().getModalSetup();
    if ((rModel.getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_STRESS_MODAL)
        && rModel.findVariable(R_VARIABLE_DISPLACEMENT) < rModel.getNVariables()
        && std::isfinite(modal.getFrequency()) && modal.getFrequency() > 0)
        messages.push_back(tr("Mode %1 · %2 Hz").arg(modal.getMode() + 1)
            .arg(QLocale().toString(modal.getFrequency(), 'g', 6)));

    if (rModel.getNSlivers() > 0)
    {
        messages.push_back("W: " + tr("Number of sliver elements") +": " + QLocale().toString(rModel.getNSlivers()));
    }
    if (rModel.getNIntersected() > 0)
    {
        messages.push_back("E: " + tr("Number of intersected elements") +": " + QLocale().toString(rModel.getNIntersected()));
    }
    else if (rModel.intersectionCheckDeferred())
    {
        messages.push_back(tr("Intersection check deferred. Run Find intersected elements from the Surface menu."));
    }
    if (rModel.getNHoleElements() > 0)
    {
        messages.push_back("E: " + tr("Number of hole elements") +": " + QLocale().toString(rModel.getNHoleElements()));
    }

    const PickList &rPickList = Application::instance()->getSession()->getPickList();
    if (!rPickList.isEmpty())
    {
        messages.append(tr("Picked entities") + ":");

        const Model &rModel = Application::instance()->getSession()->getModel(this->modelID);
        QVector<PickItem> pickItems = rPickList.getItems(this->modelID);
        std::vector<REntityGroupType> entityTypes = REntityGroup::getAllTypes();
        for (uint i=0;i<entityTypes.size();i++)
        {
            QMultiMap<QString,uint> pickedEntities;
            for (int j=0;j<pickItems.size();j++)
            {
                if (pickItems.at(j).getEntityID().getType() == entityTypes[i])
                {
                    if (pickItems.at(j).getItemType() == PICK_ITEM_HOLE_ELEMENT)
                    {
                        const QString eName = tr("Hole edge");
                        pickedEntities.insert(eName,pickedEntities.value(eName,0)+1);
                    }
                    else
                    {
                        if (pickItems.at(j).getEntityID().getType() != R_ENTITY_GROUP_NONE)
                        {
                            uint gid = rModel.getEntityGroupID(pickItems.at(j).getEntityID().getType(),pickItems.at(j).getEntityID().getEid());
                            const QString eName = rModel.getEntityGroupPtr(gid)->getName();
                            pickedEntities.insert(eName,pickedEntities.value(eName,0)+1);
                        }
                    }
                }
            }

            if (!pickedEntities.isEmpty())
            {
                QList<QString> pickedEntityNames = pickedEntities.uniqueKeys();

                foreach (const QString &pickedEntityName, pickedEntityNames)
                {
                    messages.append("    " + REntityGroup::getTypeName(entityTypes[i]) + ":  " + pickedEntityName + "    (" + QLocale().toString(pickedEntities.value(pickedEntityName)) + ")");
                }
            }
        }
    }

    if (messages.size() == 0)
    {
        return;
    }

    int offset = 10;
    int padding = 2;

    int fontPixelHeight = painter.fontInfo().pixelSize();

    int sizeX = this->width() - offset - offset;
    int sizeY = offset + (fontPixelHeight+padding)*messages.size();
    int posX = offset;
    int posY = offset;

    int colorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;

    // Outer box
    if (drawBox)
    {
        colorValue = 255 - colorValue;
        int boxColorValue = 255 - colorValue;
        painter.setPen(QColor(boxColorValue,boxColorValue,boxColorValue,255));
        painter.drawRect(posX,posY,sizeX,sizeY);
        painter.fillRect(posX,posY,sizeX,sizeY,QColor(boxColorValue,boxColorValue,boxColorValue,200));
    }

    painter.setPen(QColor(colorValue ? "#AFBECE" : "#526377"));
    for (int i=0;i<messages.size();i++)
    {
        painter.drawText(posX+padding,posY+(fontPixelHeight+padding)*(i+1),messages[i]);
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::drawInfoBox(QPainter &painter, bool drawBox)
{
    R_LOG_TRACE_IN;
    painter.setFont(QGuiApplication::font());

    QList<QString> messages;

    QStringList actionMessage;
    QString keyMouseMessage(this->actionEvent.getKeyMouseCombination());
    QString eventMessage(GLActionEvent::toString(this->actionEvent.getType()));

    if (keyMouseMessage.length() != 0)
    {
        actionMessage.append(keyMouseMessage);
    }
    if (eventMessage.length() != 0)
    {
        actionMessage.append(eventMessage);
    }
    if (actionMessage.size() > 0)
    {
        messages.append(tr("Action") + ": " + actionMessage.join(" - "));
    }

    // Detailed timing/zoom is available on demand to diagnostics and GUI tests.
    if (this->property("showViewportDiagnostics").toBool())
    {
        messages.append(tr("Zoom") + ": " + QLocale().toString(double(this->scale)));
        messages.append(tr("Model draw time") + ": " + QLocale().toString(this->modelDrawTime) + " [ms]");
    }

    if (messages.size() == 0)
    {
        R_LOG_TRACE_OUT;
        return;
    }

    int offset = 10;
    int padding = 2;

    int fontPixelHeight = painter.fontInfo().pixelSize();

    int sizeX = GLWidget::lAxisWpWidth;
    int sizeY = offset + (fontPixelHeight+padding)*messages.size();
    int posX = offset;
    int posY = this->height() - offset - GLWidget::lAxisWpHeight - sizeY;

    int colorValue = qGray(this->getGLDisplayProperties().getBgColor().rgb()) < 96 ? 255 : 0;

    // Outer box
    if (drawBox)
    {
        colorValue = 255 - colorValue;
        int boxColorValue = 255 - colorValue;
        painter.setPen(QColor(boxColorValue,boxColorValue,boxColorValue,255));
        painter.drawRect(posX,posY,sizeX,sizeY);
        painter.fillRect(posX,posY,sizeX,sizeY,QColor(boxColorValue,boxColorValue,boxColorValue,200));
    }
    painter.setPen(QColor(colorValue ? "#AFBECE" : "#526377"));
    for (int i=0;i<messages.size();i++)
    {
        painter.drawText(posX+padding,posY+(fontPixelHeight+padding)*(i+1),messages[i]);
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::applyTransformations()
{
    R_LOG_TRACE_IN;

    // Compose incremental transforms into a delta matrix — no GL matrix-stack calls.
    QMatrix4x4 delta;
    if (this->dtx != 0.0f || this->dty != 0.0f || this->dtz != 0.0f)
    {
        delta.translate(this->dtx, this->dty, this->dtz);
    }
    if (this->drx != 0.0f)
    {
        delta.rotate(this->drx, 1.0f, 0.0f, 0.0f);
    }
    if (this->dry != 0.0f)
    {
        delta.rotate(this->dry, 0.0f, 1.0f, 0.0f);
    }
    if (this->dscale != 0.0f && this->dscale != -1.0f)
    {
        this->scale *= 1.0f + this->dscale;
        if (this->scale < 1e4f)
        {
            delta.scale(1.0f + this->dscale, 1.0f + this->dscale, 1.0f + this->dscale);
        }
        else
        {
            this->scale /= 1.0f + this->dscale;
        }
    }

    // Compose: new_gMatrix = delta * old_gMatrix (no glGetDoublev readback).
    QMatrix4x4 gNew = delta * matrixFromGL(this->gMatrix);
    matrixToGL(gNew, this->gMatrix);

    R_LOG_TRACE_OUT;
}

void GLWidget::processActionEvent()
{
    R_LOG_TRACE_IN;

    GLActionEvent::Type glActionEventType = this->actionEvent.getType();

    if (glActionEventType == GLActionEvent::PickClear)
    {
        Application::instance()->getSession()->getPickList().clear();
        if (Application::instance()->getSession()->getModel(this->modelID).getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_RADIATIVE_HEAT)
        {
            // If problem type is radiation surface normal list will be always regenerated if mouse pick happens.
            for (uint i=0;i<Application::instance()->getSession()->getModel(this->modelID).getNSurfaces();i++)
            {
                this->getGLModelList().getGlSurfaceList(i).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
        }
        R_LOG_TRACE_OUT;
        return;
    }

    if (glActionEventType != GLActionEvent::PickElement &&
        glActionEventType != GLActionEvent::PickNode &&
        glActionEventType != GLActionEvent::PickHoleElement)
    {
        R_LOG_TRACE_OUT;
        return;
    }

    if (this->modalDisplacementMultiplier || this->staticDisplacementMultiplier)
    {
        QToolTip::showText(QCursor::pos(),tr("Switch to Contours to probe the result."),this);
        R_LOG_TRACE_OUT;
        return;
    }

    RR3Vector pickRayPosition;
    RR3Vector pickRayDirection;

    this->calculatePickRay(this->bpStart,this->calculateViewDepth(),pickRayPosition,pickRayDirection,true);

    PickItem pickItem;
    bool pickFound = false;
    double pickTolerance = 0.01 / double((this->mscale * this->scale));

    if (glActionEventType == GLActionEvent::PickElement)
    {
        pickFound = Application::instance()->getSession()->getModel(this->modelID).findPickedElement(pickRayPosition,pickRayDirection,pickTolerance,pickItem,this->revealPlanarGroups);
    }
    else if (glActionEventType == GLActionEvent::PickNode)
    {
        pickFound = Application::instance()->getSession()->getModel(this->modelID).findPickedNode(pickRayPosition,pickRayDirection,pickTolerance,pickItem,this->revealPlanarGroups);
    }
    else if (glActionEventType == GLActionEvent::PickHoleElement)
    {
        pickFound = Application::instance()->getSession()->getModel(this->modelID).findPickedHoleElement(pickRayPosition,pickRayDirection,pickTolerance,pickItem);
    }

    if (pickFound)
    {
        static bool itemAdded = false;
        bool actionTypeChanged = this->actionEvent.getChanged();

        if (actionTypeChanged)
        {
            itemAdded = Application::instance()->getSession()->getPickList().registerItem(pickItem);
        }
        else
        {
            if (itemAdded)
            {
                Application::instance()->getSession()->getPickList().addItem(pickItem);
            }
            else
            {
                Application::instance()->getSession()->getPickList().removeItem(pickItem);
            }
        }

        if (Application::instance()->getSession()->getModel(this->modelID).getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_RADIATIVE_HEAT)
        {
            // If problem type is radiation surface normal list will be always regenerated if mouse pick happens.
            for (uint i=0;i<Application::instance()->getSession()->getModel(this->modelID).getNSurfaces();i++)
            {
                this->getGLModelList().getGlSurfaceList(i).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
        }
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::mousePressEvent(QMouseEvent *mouseEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setMouseEvent(mouseEvent,false);
    this->bpStart = mouseEvent->pos();

    this->processActionEvent();

    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::mouseReleaseEvent(QMouseEvent *mouseEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setMouseEvent(mouseEvent,true);
    this->bpEnd = mouseEvent->pos();
    this->showRotationSphere = false;

    if (this->actionEvent.getType() == GLActionEvent::Translate)
    {
        this->dtx =   2 * (this->bpEnd.x() - this->bpStart.x()) / float(this->width());
        this->dty = - 2 * (this->bpEnd.y() - this->bpStart.y()) / float(this->width());
        this->dtz = 0.0;
    }

    this->bpStart = this->bpEnd;

    this->processActionEvent();
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::mouseMoveEvent(QMouseEvent *mouseEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setMouseEvent(mouseEvent,false);
    this->bpEnd = mouseEvent->pos();

    if (this->actionEvent.getType() == GLActionEvent::Translate)
    {
        this->showRotationSphere = true;
        this->dtx =   2 * (this->bpEnd.x() - this->bpStart.x()) / float(this->width());
        this->dty = - 2 * (this->bpEnd.y() - this->bpStart.y()) / float(this->width());
        this->dtz = 0.0;
    }
    else if (this->actionEvent.getType() == GLActionEvent::TranslateZ)
    {
        this->showRotationSphere = true;
        this->dtx = 0.0;
        this->dty = 0.0;
        this->dtz = this->scale * 2 * (this->bpEnd.y() - this->bpStart.y()) / float(this->width());
    }
    else if (this->actionEvent.getType() == GLActionEvent::Rotate)
    {
        this->showRotationSphere = true;
        this->drx = 500 * (this->bpEnd.y() - this->bpStart.y()) / float(this->width());
        this->dry = 500 * (this->bpEnd.x() - this->bpStart.x()) / float(this->width());
    }
    else if (this->actionEvent.getType() == GLActionEvent::Zoom)
    {
        this->showRotationSphere = true;
        this->dscale = (this->bpEnd.y() - this->bpStart.y()) / float(this->width());
    }
    this->bpStart = this->bpEnd;

    this->processActionEvent();
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::enterEvent(QEnterEvent *)
{
    R_LOG_TRACE_IN;
    this->setFocus();
    R_LOG_TRACE_OUT;
}

void GLWidget::leaveEvent(QEvent *)
{
    R_LOG_TRACE;
}

void GLWidget::wheelEvent(QWheelEvent *mouseEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setScrollPhase(Qt::ScrollUpdate);

    QPoint numPixels = mouseEvent->pixelDelta();
    QPoint numDegrees = mouseEvent->angleDelta();
    QPoint numSteps;
    float scaleFactor = 8.0f;

    if (!numPixels.isNull())
    {
        numSteps = numPixels;
    }
    else if (!numDegrees.isNull())
    {
        numSteps = numDegrees / 15;
    }

    float x = float(mouseEvent->position().x());
    float y = float(mouseEvent->position().y());
    float w = float(this->width());
    float h = float(this->height());

    if (this->actionEvent.getType() == GLActionEvent::TranslateZ)
    {
        this->showRotationSphere = true;
        this->dtx = 0.0;
        this->dty = 0.0;
        this->dtz = this->scale*float(numSteps.y())/(100.0f*scaleFactor);
    }
    else if (this->actionEvent.getType() == GLActionEvent::Zoom)
    {
        this->dtx = 2.0f*x/w - 1.0f;
        this->dty = 2.0f*y/h - 1.0f;
        this->dty = (0.5f - y/h)*2.0f*h/w;
//        float zoomScale = float(numSteps.y())/(10.0f*scaleFactor);
        float zoomScale = float(numSteps.y())/float(this->height());
        this->dtx *= zoomScale;
        this->dty *= zoomScale;
        this->dscale = -zoomScale;
    }

    this->actionEvent.setScrollPhase(Qt::NoScrollPhase);

    this->processActionEvent();
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::keyPressEvent(QKeyEvent *keyEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setKeyEvent(keyEvent,false);
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::keyReleaseEvent(QKeyEvent *keyEvent)
{
    R_LOG_TRACE_IN;
    this->actionEvent.setKeyEvent(keyEvent,true);
    this->showRotationSphere = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::calculateModelScale()
{
    R_LOG_TRACE_IN;
    this->mscale = float(Application::instance()->getSession()->getModel(this->getModelID()).findNodeScale());
    if (this->mscale < float(RConstants::eps))
    {
        this->mscale = float(RConstants::eps);
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::calculatePickRay(const QPoint &screenPosition, double viewDepth, RR3Vector &position, RR3Vector &direction, bool applyModelScale) const
{
    R_LOG_TRACE_IN;
    double wx = 1.0;
    double wy = double(this->height()) / double(this->width());
    double x = 2.0*wx*(double(screenPosition.x()) / double(this->width())) - wx;
    double y = 2.0*wy*(1.0 - double(screenPosition.y()) / double(this->height())) - wy;
    double vd = viewDepth;

    RRMatrix R(4,4);
    for (uint i=0;i<4;i++)
    {
        for (uint j=0;j<4;j++)
        {
            R[i][j] = this->gMatrix[4*j+i] * (applyModelScale ? double(this->mscale) : 1.0);
        }
    }
    R.invert();

    RRVector v1(4),v2(4);

    v1[0] = x;
    v1[1] = y;
    v1[2] = vd;
    v1[3] = 1.0;

    RRMatrix::mlt(R,v1,v2);

    position[0] = v2[0];
    position[1] = v2[1];
    position[2] = v2[2];

    v1[0] = x;
    v1[1] = y;
    v1[2] = 0.0;
    v1[3] = 1.0;

    RRMatrix::mlt(R,v1,v2);

    direction[0] = v2[0]-position[0];
    direction[1] = v2[1]-position[1];
    direction[2] = v2[2]-position[2];
    direction.normalize();
    R_LOG_TRACE_OUT;
}

void GLWidget::convertModelToScreen(const RR3Vector &realPosition, QPoint &screenPosition) const
{
    R_LOG_TRACE_IN;
    RRMatrix R(4,4);
    for (uint i=0;i<4;i++)
    {
        for (uint j=0;j<4;j++)
        {
            R[i][j] = this->gMatrix[4*j+i] * double(this->mscale);
        }
    }

    RRVector v1(4),v2(4);

    v1[0] = realPosition[0];
    v1[1] = realPosition[1];
    v1[2] = realPosition[2];
    v1[3] = 1.0 / double(this->mscale);

    RRMatrix::mlt(R,v1,v2);

    double wx = 1.0;
    double wy = double(this->height()) / double(this->width());

    double x = double(this->width()) * (v2[0] + wx)/(2.0*wx);
    double y = double(this->height()) * (1.0 - (v2[1] + wy)/(2.0*wy));

    screenPosition.setX(qRound(x));
    screenPosition.setY(qRound(y));
    R_LOG_TRACE_OUT;
}

void GLWidget::convertScreenToModel(const QPoint &screenPosition, RR3Vector &modelPosition)
{
    R_LOG_TRACE_IN;
    double wx = 1.0;
    double wy = double(this->height()) / double(this->width());
    double x = 2.0*wx*(double(screenPosition.x()) / double(this->width())) - wx;
    double y = 2.0*wy*(1.0 - double(screenPosition.y()) / double(this->height())) - wy;

    RRMatrix R(4,4);
    for (uint i=0;i<4;i++)
    {
        for (uint j=0;j<4;j++)
        {
            R[i][j] = this->gMatrix[4*j+i] * double(this->mscale);
        }
    }
    R.invert();

    RRVector v1(4),v2(4);

    v1[0] = x;
    v1[1] = y;
    v1[2] = 0.0;
    v1[3] = 1.0;

    RRMatrix::mlt(R,v1,v2);

    modelPosition[0] = v2[0];
    modelPosition[1] = v2[1];
    modelPosition[2] = v2[2];
    R_LOG_TRACE_OUT;
}

double GLWidget::calculateViewDepth() const
{
    R_LOG_TRACE;
    return 1000.0 * double(this->scale);
}

void GLWidget::showLight(const RGLLight &rGlLight)
{
    R_LOG_TRACE_IN;
    GLenum lightNumber = GL_LIGHT0;

    switch (rGlLight.getLightNumber())
    {
        case 0:
        {
            lightNumber = GL_LIGHT0;
            break;
        }
        case 1:
        {
            lightNumber = GL_LIGHT1;
            break;
        }
        case 2:
        {
            lightNumber = GL_LIGHT2;
            break;
        }
        case 3:
        {
            lightNumber = GL_LIGHT3;
            break;
        }
        case 4:
        {
            lightNumber = GL_LIGHT4;
            break;
        }
        case 5:
        {
            lightNumber = GL_LIGHT5;
            break;
        }
        case 6:
        {
            lightNumber = GL_LIGHT6;
            break;
        }
        case 7:
        {
            lightNumber = GL_LIGHT7;
            break;
        }
        default:
        {
            lightNumber = GL_LIGHT0;
            break;
        }
    }

    if (!rGlLight.getEnabled())
    {
        GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(lightNumber));
        R_LOG_TRACE_OUT;
        return;
    }

    GLfloat lightKa[4];
    GLfloat lightKs[4];
    GLfloat lightKd[4];
    GLfloat lightDr[3];
    GLfloat lightPs[4];

    lightKa[0] = GLfloat(rGlLight.getAmbient().redF());
    lightKa[1] = GLfloat(rGlLight.getAmbient().greenF());
    lightKa[2] = GLfloat(rGlLight.getAmbient().blueF());
    lightKa[3] = GLfloat(rGlLight.getAmbient().alphaF());

    lightKs[0] = GLfloat(rGlLight.getSpecular().redF());
    lightKs[1] = GLfloat(rGlLight.getSpecular().greenF());
    lightKs[2] = GLfloat(rGlLight.getSpecular().blueF());
    lightKs[3] = GLfloat(rGlLight.getSpecular().alphaF());

    lightKd[0] = GLfloat(rGlLight.getDiffuse().redF());
    lightKd[1] = GLfloat(rGlLight.getDiffuse().greenF());
    lightKd[2] = GLfloat(rGlLight.getDiffuse().blueF());
    lightKd[3] = GLfloat(rGlLight.getDiffuse().alphaF());

    lightDr[0] = GLfloat(rGlLight.getDirection()[0]);
    lightDr[1] = GLfloat(rGlLight.getDirection()[1]);
    lightDr[2] = GLfloat(rGlLight.getDirection()[2]);

    lightPs[0] = GLfloat(rGlLight.getPosition()[0]);
    lightPs[1] = GLfloat(rGlLight.getPosition()[1]);
    lightPs[2] = GLfloat(rGlLight.getPosition()[2]);
    lightPs[3] = 0.0;

    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(lightNumber));

    GL_SAFE_CALL(GLFunctions::contextFunctions().glLightfv(lightNumber,GL_AMBIENT,lightKa));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLightfv(lightNumber,GL_SPECULAR,lightKs));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLightfv(lightNumber,GL_DIFFUSE,lightKd));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLightfv(lightNumber,GL_SPOT_DIRECTION,lightDr));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLightfv(lightNumber,GL_POSITION,lightPs));
    R_LOG_TRACE_OUT;
}

GLint GLWidget::project(GLdouble objx, GLdouble objy, GLdouble objz,
                        const GLdouble model[16], const GLdouble proj[16],
                        const GLint viewport[4],
                        GLdouble *winx, GLdouble *winy, GLdouble *winz)
{
    R_LOG_TRACE_IN;
    GLdouble in[4], out[4];

    in[0] = objx;
    in[1] = objy;
    in[2] = objz;
    in[3] = 1.0;

    this->transformPoint(out, model, in);
    this->transformPoint(in, proj, out);

    if (in[3] == 0.0)
    {
        R_LOG_TRACE_OUT;
        return GL_FALSE;
    }

    in[0] /= in[3];
    in[1] /= in[3];
    in[2] /= in[3];

    *winx = viewport[0] / this->desktopDevicePixelRatio + (1 + in[0]) * (viewport[2] / this->desktopDevicePixelRatio) / 2;
    *winy = viewport[1] / this->desktopDevicePixelRatio + (1 + in[1]) * (viewport[3] / this->desktopDevicePixelRatio) / 2;

    *winz = (1 + in[2]) / 2;
    R_LOG_TRACE_OUT;
    return GL_TRUE;
}

void GLWidget::transformPoint(GLdouble out[4], const GLdouble m[16], const GLdouble in[4])
{
    R_LOG_TRACE_IN;
    #define M(row,col)  m[col*4+row]
    out[0] = M(0, 0) * in[0] + M(0, 1) * in[1] + M(0, 2) * in[2] + M(0, 3) * in[3];
    out[1] = M(1, 0) * in[0] + M(1, 1) * in[1] + M(1, 2) * in[2] + M(1, 3) * in[3];
    out[2] = M(2, 0) * in[0] + M(2, 1) * in[1] + M(2, 2) * in[2] + M(2, 3) * in[3];
    out[3] = M(3, 0) * in[0] + M(3, 1) * in[1] + M(3, 2) * in[2] + M(3, 3) * in[3];
    #undef M
    R_LOG_TRACE_OUT;
}

void GLWidget::resetView(float xRotation, float yRotation, float zRotation)
{
    R_LOG_TRACE_IN;
    this->scale = 1.0;

    this->calculateModelScale();

    double xmin, xmax, ymin, ymax, zmin, zmax;
    Application::instance()->getSession()->getModel(this->getModelID())
        .findNodeLimits(xmin,xmax,ymin,ymax,zmin,zmax);
    const QVector3D center(float((xmin + xmax) * 0.5 * this->mscale),
                          float((ymin + ymax) * 0.5 * this->mscale),
                          float((zmin + zmax) * 0.5 * this->mscale));

    // Build the initial view matrix entirely on the CPU — no GL readback needed.
    QMatrix4x4 m;
    m.rotate(xRotation, 1.0f, 0.0f, 0.0f);
    m.rotate(yRotation, 0.0f, 1.0f, 0.0f);
    m.rotate(zRotation, 0.0f, 0.0f, 1.0f);

    // lMatrix = rotation only (used for the local-axis indicator).
    matrixToGL(m, this->lMatrix);

    // Fit the rotated bounds within the viewport while leaving a margin for tools.
    float halfWidth = 0.f, halfHeight = 0.f;
    for (const double x : {xmin, xmax})
        for (const double y : {ymin, ymax})
            for (const double z : {zmin, zmax})
            {
                const auto projected = m.map(QVector3D(float(x * this->mscale), float(y * this->mscale),
                                                        float(z * this->mscale)) - center);
                halfWidth = std::max(halfWidth,std::abs(projected.x()));
                halfHeight = std::max(halfHeight,std::abs(projected.y()));
            }
    if (this->width() > 0 && this->height() > 0)
    {
        const float aspect = float(this->height()) / float(this->width());
        const float halfSpan = std::max(halfWidth, halfHeight / aspect);
        if (halfSpan > 0.f) this->scale = std::clamp(0.79f / halfSpan, 0.1f, 10.f);
    }
    m.translate(-center);

    // gMatrix = rotation + translation (used for the main scene).
    matrixToGL(m, this->gMatrix);

    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::setClippingPlane(bool enabled, double distance)
{
    R_LOG_TRACE_IN;
    this->clippingPlaneEnabled = enabled;
    this->clippingPlaneDistance = distance;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEntityVisibilityChanged(uint modelID, REntityGroupType, uint, bool )
{
    if (this->modelID != modelID) return;
    if (this->staticDisplacementMultiplier) this->invalidateStaticAnimation();
    R_LOG_TRACE_IN;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onDisplayPropertiesChanged(uint modelID, REntityGroupType elementGrpType, uint entityID)
{
    R_LOG_TRACE_IN;

    if (this->staticDisplacementMultiplier && this->modelID == modelID) this->invalidateStaticAnimation();
    if (this->modelID != modelID)
    {
        R_LOG_TRACE_OUT;
        return;
    }

    switch (elementGrpType)
    {
        case R_ENTITY_GROUP_POINT:
            if (this->glModelList.getNGlPointLists() > entityID)
            {
                this->glModelList.getGlPointList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                this->glModelList.getGlPointList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                this->glModelList.getGlPointList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
            }
            break;
        case R_ENTITY_GROUP_LINE:
            if (this->glModelList.getNGlLineLists() > entityID)
            {
                this->glModelList.getGlLineList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                this->glModelList.getGlLineList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                this->glModelList.getGlLineList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
            }
            break;
        case R_ENTITY_GROUP_SURFACE:
            if (this->glModelList.getNGlSurfaceLists() > entityID)
            {
                this->glModelList.getGlSurfaceList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                this->glModelList.getGlSurfaceList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                this->glModelList.getGlSurfaceList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
            }
            break;
        case R_ENTITY_GROUP_VOLUME:
            if (this->glModelList.getNGlVolumeLists() > entityID)
            {
                this->glModelList.getGlVolumeList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                this->glModelList.getGlVolumeList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                this->glModelList.getGlVolumeList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
            }
            break;
        case R_ENTITY_GROUP_VECTOR_FIELD:
            if (this->glModelList.getNGlVectorFieldLists() > entityID)
            {
                this->glModelList.getGlVectorFieldList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
            break;
        case R_ENTITY_GROUP_SCALAR_FIELD:
            if (this->glModelList.getNGlScalarFieldLists() > entityID)
            {
                this->glModelList.getGlScalarFieldList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
            break;
        case R_ENTITY_GROUP_STREAM_LINE:
            if (this->glModelList.getNGlStreamLineLists() > entityID)
            {
                this->glModelList.getGlStreamLineList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
            break;
        case R_ENTITY_GROUP_CUT:
            if (this->glModelList.getNGlCutLists() > entityID)
            {
                this->glModelList.getGlCutList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
            break;
        case R_ENTITY_GROUP_ISO:
            if (this->glModelList.getNGlIsoLists() > entityID)
            {
                this->glModelList.getGlIsoList(entityID).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
            }
            break;
        default:
            break;
    }

    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onVariableDataChanged(uint modelID, RVariableType variableType)
{
    if (this->staticDisplacementMultiplier && this->modelID == modelID) this->invalidateStaticAnimation();
    R_LOG_TRACE_IN;

    if (this->modelID != modelID)
    {
        R_LOG_TRACE_OUT;
        return;
    }

    Model &rModel = Application::instance()->getSession()->getModel(this->modelID);

    try
    {

        if (this->glModelList.getNGlPointLists() > 0)
        {
            for (uint j=0;j<rModel.getNPoints();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getPoint(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end())
                {
                    this->glModelList.getGlPointList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlPointList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlPointList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
            }
        }

        if (this->glModelList.getNGlLineLists() > 0)
        {
            for (uint j=0;j<rModel.getNLines();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getLine(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end())
                {
                    this->glModelList.getGlLineList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlLineList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlLineList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
            }
        }

        if (this->glModelList.getNGlSurfaceLists() > 0)
        {
            for (uint j=0;j<rModel.getNSurfaces();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getSurface(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end())
                {
                    this->glModelList.getGlSurfaceList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlSurfaceList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlSurfaceList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
            }
        }

        if (this->glModelList.getNGlVolumeLists() > 0)
        {
            for (uint j=0;j<rModel.getNVolumes();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getVolume(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end())
                {
                    this->glModelList.getGlVolumeList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlVolumeList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlVolumeList(j).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
            }
        }

        if (this->glModelList.getNGlVectorFieldLists() > 0)
        {
            for (uint j=0;j<rModel.getNVectorFields();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getVectorField(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end() || rModel.getVectorField(j).getVariableType() == variableType)
                {
                    this->glModelList.getGlVectorFieldList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
            }
        }

        if (this->glModelList.getNGlScalarFieldLists() > 0)
        {
            for (uint j=0;j<rModel.getNScalarFields();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getScalarField(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end() || rModel.getScalarField(j).getVariableType() == variableType)
                {
                    this->glModelList.getGlScalarFieldList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
            }
        }

        if (this->glModelList.getNGlStreamLineLists() > 0)
        {
            for (uint j=0;j<rModel.getNStreamLines();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getStreamLine(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end() || rModel.getStreamLine(j).getVariableType() == variableType)
                {
                    this->glModelList.getGlStreamLineList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
            }
        }

        if (this->glModelList.getNGlCutLists() > 0)
        {
            for (uint j=0;j<rModel.getNCuts();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getCut(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end())
                {
                    this->glModelList.getGlCutList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
            }
        }

        if (this->glModelList.getNGlIsoLists() > 0)
        {
            for (uint j=0;j<rModel.getNIsos();j++)
            {
                const std::map<RVariableType,REntityGroupVariableDisplayTypeMask> &egVarData = rModel.getIso(j).getData().getVariableData();
                if (egVarData.find(variableType) != egVarData.end() || rModel.getIso(j).getVariableType() == variableType)
                {
                    this->glModelList.getGlIsoList(j).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
            }
        }
    }
    catch (const RError &rError)
    {
        RLogger::error("Failed to handle event. %s",rError.getMessage().toUtf8().constData());
    }

    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onVariableDataChanged(const SessionEntityID &entityID, RVariableType)
{
    if (this->staticDisplacementMultiplier && this->modelID == entityID.getMid()) this->invalidateStaticAnimation();
    R_LOG_TRACE_IN;

    if (this->modelID != entityID.getMid())
    {
        R_LOG_TRACE_OUT;
        return;
    }

    try
    {
        switch (entityID.getType())
        {
            case R_ENTITY_GROUP_POINT:
                if (this->glModelList.getNGlPointLists() > entityID.getEid())
                {
                    this->glModelList.getGlPointList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlPointList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlPointList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
                break;
            case R_ENTITY_GROUP_LINE:
                if (this->glModelList.getNGlLineLists() > entityID.getEid())
                {
                    this->glModelList.getGlLineList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlLineList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlLineList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
                break;
            case R_ENTITY_GROUP_SURFACE:
                if (this->glModelList.getNGlSurfaceLists() > entityID.getEid())
                {
                    this->glModelList.getGlSurfaceList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlSurfaceList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlSurfaceList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
                break;
            case R_ENTITY_GROUP_VOLUME:
                if (this->glModelList.getNGlVolumeLists() > entityID.getEid())
                {
                    this->glModelList.getGlVolumeList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                    this->glModelList.getGlVolumeList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_ELEMENT);
                    this->glModelList.getGlVolumeList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_PICK_NODE);
                }
                break;
            case R_ENTITY_GROUP_VECTOR_FIELD:
                if (this->glModelList.getNGlVectorFieldLists() > entityID.getEid())
                {
                    this->glModelList.getGlVectorFieldList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
                break;
            case R_ENTITY_GROUP_SCALAR_FIELD:
                if (this->glModelList.getNGlScalarFieldLists() > entityID.getEid())
                {
                    this->glModelList.getGlScalarFieldList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
                break;
            case R_ENTITY_GROUP_STREAM_LINE:
                if (this->glModelList.getNGlStreamLineLists() > entityID.getEid())
                {
                    this->glModelList.getGlStreamLineList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
                break;
            case R_ENTITY_GROUP_CUT:
                if (this->glModelList.getNGlCutLists() > entityID.getEid())
                {
                    this->glModelList.getGlCutList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
                break;
            case R_ENTITY_GROUP_ISO:
                if (this->glModelList.getNGlIsoLists() > entityID.getEid())
                {
                    this->glModelList.getGlIsoList(entityID.getEid()).setListInvalid(GL_ENTITY_LIST_ITEM_NORMAL);
                }
                break;
            default:
                break;
        }
    }
    catch (const RError &rError)
    {
        RLogger::error("Failed to handle event. %s",rError.getMessage().toUtf8().constData());
    }

    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onModelChanged(uint modelID)
{
    if (this->staticDisplacementMultiplier && this->modelID == modelID) this->invalidateStaticAnimation();
    R_LOG_TRACE_IN;
    if (this->modelID != modelID)
    {
        R_LOG_TRACE_OUT;
        return;
    }
    this->calculateModelScale();
    this->glModelList.clear();
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onResultsChanged(uint modelID)
{
    if (this->staticDisplacementMultiplier && this->modelID == modelID) this->invalidateStaticAnimation();
    R_LOG_TRACE_IN;
    if (this->modelID != modelID)
    {
        R_LOG_TRACE_OUT;
        return;
    }
    this->glModelList.invalidateAll();
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawStreamLinePosition(const RR3Vector &streamLinePosition)
{
    R_LOG_TRACE_IN;
    this->drawStreamLinePosition = true;
    this->streamLinePosition = streamLinePosition;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawStreamLinePosition()
{
    R_LOG_TRACE_IN;
    this->drawStreamLinePosition = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawScaleOrigin(const RR3Vector &scaleOrigin)
{
    R_LOG_TRACE_IN;
    this->drawScaleOrigin = true;
    this->scaleOrigin = scaleOrigin;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawScaleOrigin()
{
    R_LOG_TRACE_IN;
    this->drawScaleOrigin = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawRotationOrigin(const RR3Vector &rotationOrigin)
{
    R_LOG_TRACE_IN;
    this->drawRotationOrigin = true;
    this->rotationOrigin = rotationOrigin;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawRotationOrigin()
{
    R_LOG_TRACE_IN;
    this->drawRotationOrigin = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawLocalDirections(const QList<RLocalDirection> &localDirections)
{
    R_LOG_TRACE_IN;
    this->drawLocalDirections = true;
    this->localDirections = localDirections;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawLocalDirections()
{
    R_LOG_TRACE_IN;
    this->drawLocalDirections = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawCutPlane(const RPlane &plane)
{
    R_LOG_TRACE_IN;
    this->drawCutPlane = true;
    this->cutPlane = plane;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawCutPlane()
{
    this->drawCutPlane = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onBeginDrawMoveNodes(const QMap<SessionNodeID, RR3Vector> &nodesToMove)
{
    R_LOG_TRACE_IN;
    this->nodesToMove = nodesToMove;
    this->drawMoveNodes = true;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onEndDrawMoveNodes()
{
    R_LOG_TRACE_IN;
    this->drawMoveNodes = false;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onDrawObjectAdded()
{
    R_LOG_TRACE_IN;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onDrawObjectRemoved()
{
    R_LOG_TRACE_IN;
    this->update();
    R_LOG_TRACE_OUT;
}

void GLWidget::onDrawObjectChanged(uint)
{
    R_LOG_TRACE_IN;
    this->update();
    R_LOG_TRACE_OUT;
}

const GLModelList &GLWidget::getGLModelList() const
{
    R_LOG_TRACE;
    if (!this->useGlVoidModelList && this->staticAnimationEndpoint == 0.0) return this->staticUndeformedList;
    return this->useGlVoidModelList ? this->glVoidModelList : this->glModelList;
}

GLModelList &GLWidget::getGLModelList()
{
    R_LOG_TRACE;
    if (!this->useGlVoidModelList && this->staticAnimationEndpoint == 0.0) return this->staticUndeformedList;
    return this->useGlVoidModelList ? this->glVoidModelList : this->glModelList;
}

const GLActionEvent &GLWidget::getGLActionEvent() const
{
    R_LOG_TRACE;
    return this->actionEvent;
}

const GLDisplayProperties &GLWidget::getGLDisplayProperties() const
{
    R_LOG_TRACE;
    return this->displayProperties;
}

GLDisplayProperties &GLWidget::getGLDisplayProperties()
{
    R_LOG_TRACE;
    return this->displayProperties;
}

bool GLWidget::getUseGLVoidModelList() const
{
    R_LOG_TRACE;
    return this->useGlVoidModelList;
}

void GLWidget::setUseGLVoidModelList(bool useGlVoidModelList)
{
    R_LOG_TRACE_IN;
    this->useGlVoidModelList = useGlVoidModelList;
    R_LOG_TRACE_OUT;
}

bool GLWidget::getTwoSidedFace() const
{
    R_LOG_TRACE;
    return this->twoSidedFace;
}

void GLWidget::setTwoSidedFace(bool twoSidedFace)
{
    R_LOG_TRACE_IN;
    if (this->twoSidedFace != twoSidedFace)
    {
        this->twoSidedFace = twoSidedFace;
        Application::instance()->getSession()->setModelChanged(this->modelID);
    }
    R_LOG_TRACE_OUT;
}

void GLWidget::takeScreenShot(const QString &fileName)
{
    R_LOG_TRACE_IN;
    this->saveScreenShot(QPixmap::fromImage(this->grabFramebuffer()),fileName);
    R_LOG_TRACE_OUT;
}

void GLWidget::saveScreenShot(const QPixmap &screenShot, const QString &fileName)
{
    R_LOG_TRACE_IN;
    QString format = "PNG";
    QString saveFileName(fileName);

    QList<QString> supportedFormats = ApplicationSettings::getSupportedImageFormats();

    if (saveFileName.isEmpty())
    {
        QString filter;

        if (supportedFormats.size() > 0)
        {
            filter = tr("Image files") + QString(" (");

            for (int i=0;i<supportedFormats.size();i++)
            {
                filter += QString("*.%1 ").arg(supportedFormats[i].toLower());
            }

            filter += QString(");;");

            for (int i=0;i<supportedFormats.size();i++)
            {
                filter += QString("%1 (*.%2);;").arg(supportedFormats[i].toUpper(),supportedFormats[i].toLower());
            }
        }
        filter += "All Files (*)";

        saveFileName = QFileDialog::getSaveFileName(Application::instance()->getMainWindow(),
                                                    tr("Save screenshot as"),
                                                    Application::instance()->getSession()->getModel(this->modelID).buildScreenShotFileName(format.toLower()),
                                                    filter);
    }

    if (!saveFileName.isEmpty())
    {
        QFileInfo fi(saveFileName);
        QString suffix(fi.suffix().toUpper());

        for (int i=0;i<supportedFormats.size();i++)
        {
            if (suffix == supportedFormats[i].toUpper())
            {
                format = suffix;
            }
        }

        RLogger::info("Saving screen-shot file \'%s\' in format \'%s\'.\n",saveFileName.toUtf8().constData(), format.toUtf8().constData());
        screenShot.save(saveFileName, format.toUtf8().constData());
    }
    R_LOG_TRACE_OUT;
}

GLShaderProgram &GLWidget::getMainShaderProgram()
{
    return this->mainShaderProgram;
}

void GLWidget::qglColor(const QColor &color)
{
    R_LOG_TRACE_IN;
    this->currentGLColor = color;
    // Route through GLFunctions so the colour is captured during VBO recording.
    GLFunctions::color4ub(GLubyte(color.red()), GLubyte(color.green()), GLubyte(color.blue()), GLubyte(color.alpha()));
    R_LOG_TRACE_OUT;
}

void GLWidget::qglClearColor(const QColor &clearColor)
{
    R_LOG_TRACE_IN;
    GL_SAFE_CALL(GLFunctions::contextFunctions().glClearColor(GLclampf(clearColor.redF()),
                              GLclampf(clearColor.greenF()),
                              GLclampf(clearColor.blueF()),
                              GLclampf(clearColor.alphaF())));
    R_LOG_TRACE_OUT;
}

void GLWidget::renderText(double x, double y, double z, const QString &str, const QFont &font)
{
    R_LOG_TRACE_IN;
    // Project the 3D point to 2D screen coordinates.
    // We still need the current modelview (it changes per-draw-call for mscale etc.),
    // but we use the cached projMatrix to avoid that readback.
    int height = this->height();
    GLdouble model[16];
    GLint view[4];
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetDoublev(GL_MODELVIEW_MATRIX, model));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetIntegerv(GL_VIEWPORT, &view[0]));
    GLdouble textPosX = 0, textPosY = 0, textPosZ = 0;
    this->project(x, y, z,
                  model, this->projMatrix, &view[0],
                  &textPosX, &textPosY, &textPosZ);
    textPosY = height - textPosY; // y is inverted

    // Use the cached draw color instead of glGetDoublev(GL_CURRENT_COLOR).
    QColor fontColor = this->currentGLColor;

    this->glTextRenderer.add(GLTextRendererItem(fontColor,font,QPointF(textPosX, textPosY)," " + str));
    R_LOG_TRACE_OUT;
}
