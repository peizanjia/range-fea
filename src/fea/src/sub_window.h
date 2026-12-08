#ifndef SUB_WINDOW_H
#define SUB_WINDOW_H

#include <QMdiSubWindow>
#include <QToolBar>

#include "gl_widget.h"
#include "planar_region.h"

class PlanarCanvas;
class QPainterPath;
class QStackedWidget;
class QToolButton;

class SubWindow : public QMdiSubWindow
{

    Q_OBJECT

    private:

        //! Create sub window.
        void createSubWindow();
        void updateViewport();
        void createPlanarCanvas();
        void commitPlanarSketch(const QPainterPath &path, double edgeLength = 0,
                                PlanarRegion::ElementFamily family = PlanarRegion::ElementFamily::Tri1,
                                PlanarRegion::Backend backend = PlanarRegion::Backend::Native);
        QStackedWidget *viewports;
        PlanarCanvas *canvas = nullptr;
        QToolButton *viewToggle;
        bool planarGeometry = false;
        bool preferSpatialView = false;
        bool resultsWorkspace = false;
        bool planarAnnotationsVisible = true;

    protected:

        //! Model ID.
        uint modelID;
        //! OpenGL widget.
        GLWidget *glWidget;
        //! Toolbar.
        QToolBar *toolBar;

    public:

        //! Constructor.
        explicit SubWindow(uint modelID, QWidget *parent = nullptr);

        //! Return model ID.
        uint getModelID() const;

        //! Set new model ID.
        void setModelID(uint modelID);

        //! Return pointer to GLWidget.
        GLWidget *getGlWidget() const;
        void refreshViewportKind();
        void showPlanarMeshDialog();
        void setResultsWorkspace(bool active);
        void setPlanarAnnotationsVisible(bool visible);

    protected:

        //! Window close event.
        void closeEvent(QCloseEvent *closeEvent);

    signals:

        //! Closed signal.
        void closed(uint modelID);
        void canvasEntityPicked(uint modelID);

    public slots:

        //! Export the active viewport using the existing screenshot flow.
        void onScreenshot();

    protected slots:

        //! Reset to origin.
        void onResetO();

        //! Reset to X plane.
        void onResetX();

        //! Reset to Y plane.
        void onResetY();

        //! Reset to Z plane.
        void onResetZ();

        //! Take screenshot.
        void onSessionScreenshot(uint modelID, const QString &fileName);

        //! Show model edges.
        void onShowModelEdgesToggled(bool checked);

        //! Show errors.
        void onShowErrorsToggled(bool checked);

        //! Back side color check toggled.
        void onTwoSideFaceChanged(Qt::CheckState state);

        //! Edit preferences.
        void onPreferences();

        //! Toolbar icon size has changed.
        void onToolbarIconSizeChanged(int toolbarIconSize);

};

#endif /* SUB_WINDOW_H */
