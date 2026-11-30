#ifndef COURSEWORK_STUDY_WIDGET_H
#define COURSEWORK_STUDY_WIDGET_H

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPolygonF>
#include <QSet>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QTabWidget;
class QTableWidget;
class QTimer;
class QVBoxLayout;
class SeriesPlotWidget;
class CourseworkMeshCanvas;

//! Inspect frozen results packaged from the native coursework benchmarks.
class CourseworkStudyWidget : public QWidget
{
    Q_OBJECT
public:
    explicit CourseworkStudyWidget(QWidget *parent = nullptr);
    bool openStudy(const QString &path, QString *error = nullptr);
    bool exportSamples(const QString &path, QString *error = nullptr) const;

protected:
    void hideEvent(QHideEvent *event) override;

private:
    struct View
    {
        QString title, summary, marker;
        QStringList headers, units;
        QList<QList<double>> rows;
        QList<QList<int>> charts;
        bool axisIndex = false;
    };

    QList<View> views;
    QList<QPolygonF> triangles;
    QHash<QString,QSet<int>> meshMarks;
    QJsonObject sources;
    QString inputPath, inputHash;
    QList<SeriesPlotWidget *> plots;
    QComboBox *viewChoice;
    QPushButton *exportButton;
    QPushButton *play;
    QSlider *cursor;
    QTimer *playback;
    QElapsedTimer playbackClock;
    double playbackStart = 0.0;
    QLabel *details, *cursorText, *status;
    QVBoxLayout *chartLayout;
    QTableWidget *samples;
    QTabWidget *tabs;
    CourseworkMeshCanvas *meshCanvas;

    void showView(int index);
    void selectSample(int index);
};

#endif
