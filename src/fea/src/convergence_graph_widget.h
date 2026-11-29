#ifndef CONVERGENCE_GRAPH_WIDGET_H
#define CONVERGENCE_GRAPH_WIDGET_H

#include <QWidget>

#include "convergence_graph_object.h"

class QComboBox;
class QLabel;
class QPushButton;
class SeriesPlotWidget;

class ConvergenceGraphWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ConvergenceGraphWidget(const QString &convergenceFileName, QWidget *parent = nullptr);

private:
    ConvergenceGraphObject source;
    QString sourceId;
    QStringList columnNames;
    QComboBox *dataColumnCombo;
    QComboBox *scaleCombo;
    SeriesPlotWidget *plot;
    QLabel *statusLabel;
    QPushButton *samplesButton;

    void refreshSource();
    void selectDefaultScale();
    void updatePlot();
    void showSamples();
};

#endif // CONVERGENCE_GRAPH_WIDGET_H
