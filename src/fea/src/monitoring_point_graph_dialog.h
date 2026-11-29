#ifndef MONITORING_POINT_GRAPH_DIALOG_H
#define MONITORING_POINT_GRAPH_DIALOG_H

#include <QDialog>
#include <QMap>
#include <QComboBox>
#include <QTreeWidget>

#include "graph_data.h"

#include <rml_monitoring_point.h>
#include "series_plot_widget.h"

class MonitoringPointGraphDialog : public QDialog
{

    Q_OBJECT

    protected:

        //! Source identity retained verbatim for display and export.
        QString sourceFileName;

        //! Monitoring points agregated structure.
        struct Sample
        {
            uint index;
            RRVector values;
        };
        QMap<RMonitoringPoint,QVector<Sample>> data;
        //! Monitoring points combo box.
        QComboBox *monitoringPointsCombo;
        //! Monitoring point values tree widget.
        QTreeWidget *valuesTree;

    public:

        //! Constructor.
        explicit MonitoringPointGraphDialog(const QString &monitoringFileName, QWidget *parent = nullptr);

        //! Execute dialog.
        int exec();

    protected:

        //! Read data from file.
        void readDataFromFile(const QString &fileName);

        //! Populate values tree widget.
        void populateValuesTree();

        //! Labels and graph for the selected recorded history.
        QStringList valueLabels() const;
        GraphData selectedGraphData() const;
        SeriesPlotWidget::Dataset selectedPlotDataset(int component) const;

        //! Atomically export the selected history, reporting failures to the caller.
        bool exportCsv(const QString &fileName, QString *errorMessage) const;

        //! Dislpay graph dialog.
        void displayInGraph();

    protected slots:

        //! Monitoring point combo current index changed.
        void onCurrentIndexChanged(int);

        //! Display values in graph button clicked.
        void onDisplayInGraphClicked();

};

#endif // MONITORING_POINT_GRAPH_DIALOG_H
