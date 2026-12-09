#include "gl_functions.h"
#include "gl_axis.h"
#include "gl_state_cache.h"
#include "gl_widget.h"

void GLAxis::_init(const GLAxis *pGlAxis)
{
    if (pGlAxis)
    {
        this->type = pGlAxis->type;
        this->size = pGlAxis->size;
        this->name = pGlAxis->name;
    }
}

GLAxis::GLAxis(GLWidget *glWidget, GLAxisType type, const QString &name)
    : GLObject(glWidget)
    , type(type)
    , size(1.0)
    , name(name)
{
    this->_init();
}

GLAxis::GLAxis(const GLAxis &glAxis) : GLObject(glAxis)
{
    this->_init(&glAxis);
}

GLAxis::~GLAxis()
{
}

GLAxis & GLAxis::operator =(const GLAxis &glAxis)
{
    this->GLObject::operator =(glAxis);
    this->_init(&glAxis);
    return (*this);
}

GLAxisType GLAxis::getType() const
{
    return this->type;
}

void GLAxis::setType(GLAxisType type)
{
    this->type = type;
}

float GLAxis::getSize() const
{
    return this->size;
}

void GLAxis::setSize(float size)
{
    this->size = size;
}

void GLAxis::initialize()
{
    // Save current settings
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetBooleanv(GL_DEPTH_TEST, &this->depthTestEnabled));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetBooleanv(GL_LINE_SMOOTH, &this->lineSmoothEnabled));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetIntegerv(GL_LINE_SMOOTH_HINT, &this->lineSmoothHint));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetBooleanv(GL_NORMALIZE, &this->normalizeEnabled));
    this->lightingEnabled = GLStateCache::instance().getLighting();
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetFloatv(GL_LINE_WIDTH, &this->lineWidth));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glGetBooleanv(GL_CULL_FACE, &this->cullFaceEnabled));
    // Initialize environment
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_DEPTH_TEST));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_LINE_SMOOTH));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_NORMALIZE));
    GLStateCache::instance().disableLighting();
    GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_CULL_FACE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLineWidth(1.0f));
}

void GLAxis::finalize()
{
    // Restore previous environment
    GL_SAFE_CALL(this->depthTestEnabled ? GLFunctions::contextFunctions().glEnable(GL_DEPTH_TEST) : GLFunctions::contextFunctions().glDisable(GL_DEPTH_TEST));
    GL_SAFE_CALL(this->lineSmoothEnabled ? GLFunctions::contextFunctions().glEnable(GL_LINE_SMOOTH) : GLFunctions::contextFunctions().glDisable(GL_LINE_SMOOTH));
    GL_SAFE_CALL(this->normalizeEnabled ? GLFunctions::contextFunctions().glEnable(GL_NORMALIZE) :GLFunctions::contextFunctions().glDisable(GL_NORMALIZE));
    GLStateCache::instance().setLighting(this->lightingEnabled);
    GL_SAFE_CALL(this->cullFaceEnabled ? GLFunctions::contextFunctions().glEnable(GL_CULL_FACE) : GLFunctions::contextFunctions().glDisable(GL_CULL_FACE));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glLineWidth(this->lineWidth));
    GL_SAFE_CALL(GLFunctions::contextFunctions().glHint(GL_LINE_SMOOTH_HINT, GLenum(this->lineSmoothHint)));
//    glBlendFunc(GL_SRC_ALPHA, this->bendAlphaFunc);
}

void GLAxis::draw()
{
    GLfloat axisScale = this->getSize();

    const bool dark = this->getGLWidget()->getGLDisplayProperties().getBgColor().lightness() < 128;
    QColor red(dark ? "#F49B9B" : "#AE3542");
    QColor green(dark ? "#8ED5AF" : "#23734C");
    QColor blue(dark ? "#A8C9FF" : "#235AAB");
    QColor gray(dark ? "#647688" : "#B5C3CF");

    QString postFix(this->name.length() == 0 ? QString() : QString(" - ") + this->name);

    switch (this->getType())
    {
        case GL_AXIS_GLOBAL:
        {
            this->getGLWidget()->qglColor(red);
            this->getGLWidget()->renderText(double(axisScale),0.0,0.0,QString("X") + postFix);

            this->getGLWidget()->qglColor(green);
            this->getGLWidget()->renderText(0.0,double(axisScale),0.0,QString("Y") + postFix);

            this->getGLWidget()->qglColor(blue);
            this->getGLWidget()->renderText(0.0,0.0,double(axisScale),QString("Z") + postFix);

            GLboolean stipple;
            GL_SAFE_CALL(GLFunctions::contextFunctions().glGetBooleanv(GL_LINE_STIPPLE,&stipple));

            GL_SAFE_CALL(GLFunctions::contextFunctions().glPushAttrib(GL_ENABLE_BIT));

            GL_SAFE_CALL(GLFunctions::contextFunctions().glLineStipple(6, 0xAAAA));
            GL_SAFE_CALL(GLFunctions::contextFunctions().glEnable(GL_LINE_STIPPLE));

            GLFunctions::begin(GL_LINES);

            this->getGLWidget()->qglColor(red);
            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f( axisScale,  0.0f,  0.0f);

            this->getGLWidget()->qglColor(green);
            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f(  0.0f, axisScale,  0.0f);

            this->getGLWidget()->qglColor(blue.lighter());
            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f(  0.0f,  0.0f, axisScale);

            GLFunctions::end();

            this->getGLWidget()->qglColor(gray);

            GLFunctions::begin(GL_LINES);

            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f( -axisScale,  0.0f,  0.0f);

            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f(  0.0f, -axisScale,  0.0f);

            GLFunctions::vertex3f(  0.0f,  0.0f,  0.0f);
            GLFunctions::vertex3f(  0.0f,  0.0f, -axisScale);

            GLFunctions::end();

            GL_SAFE_CALL(GLFunctions::contextFunctions().glPopAttrib());

            if (!stipple)
            {
                GL_SAFE_CALL(GLFunctions::contextFunctions().glDisable(GL_LINE_STIPPLE));
            }
            break;
        }
        case GL_AXIS_LOCAL:
        {
            // Fine orientation triad; labels stay legible on both theme surfaces.
            GLFunctions::begin(GL_LINES);
            this->getGLWidget()->qglColor(red);
            GLFunctions::vertex3f(0.0f, 0.0f, 0.0f);
            GLFunctions::vertex3f(axisScale, 0.0f, 0.0f);
            this->getGLWidget()->qglColor(green);
            GLFunctions::vertex3f(0.0f, 0.0f, 0.0f);
            GLFunctions::vertex3f(0.0f, axisScale, 0.0f);
            this->getGLWidget()->qglColor(blue);
            GLFunctions::vertex3f(0.0f, 0.0f, 0.0f);
            GLFunctions::vertex3f(0.0f, 0.0f, axisScale);
            GLFunctions::end();
            this->getGLWidget()->qglColor(red);
            this->getGLWidget()->renderText(double(axisScale),0.0,0.0,QStringLiteral("X"));
            this->getGLWidget()->qglColor(green);
            this->getGLWidget()->renderText(0.0,double(axisScale),0.0,QStringLiteral("Y"));
            this->getGLWidget()->qglColor(blue);
            this->getGLWidget()->renderText(0.0,0.0,double(axisScale),QStringLiteral("Z"));
            break;
        }
        case GL_AXIS_NONE:
        case GL_AXIS_POSITION:
        default:
        {
            this->getGLWidget()->qglColor(QColor(dark ? "#E9F0F7" : "#182738"));
            this->getGLWidget()->renderText(double(axisScale),0.0,0.0,QString("X") + postFix);

            this->getGLWidget()->qglColor(QColor(dark ? "#E9F0F7" : "#182738"));
            this->getGLWidget()->renderText(0.0,double(axisScale),0.0,QString("Y") + postFix);

            this->getGLWidget()->qglColor(QColor(dark ? "#E9F0F7" : "#182738"));
            this->getGLWidget()->renderText(0.0,0.0,double(axisScale),QString("Z") + postFix);

            GLFunctions::begin(GL_LINES);

            this->getGLWidget()->qglColor(gray);

            GLFunctions::vertex3f(  axisScale,  0.0f,  0.0f);
            GLFunctions::vertex3f( -axisScale,  0.0f,  0.0f);

            GLFunctions::vertex3f(  0.0f,  axisScale,  0.0f);
            GLFunctions::vertex3f(  0.0f, -axisScale,  0.0f);

            GLFunctions::vertex3f(  0.0f,  0.0f,  axisScale);
            GLFunctions::vertex3f(  0.0f,  0.0f, -axisScale);

            GLFunctions::end();
            break;
        }
    }
}
