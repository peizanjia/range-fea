#ifndef PIEZO_COMPARISON_WIDGET_H
#define PIEZO_COMPARISON_WIDGET_H

#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <array>
#include <memory>

class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QTableWidget;
class QTableView;
class SeriesPlotWidget;
class PiezoComparisonTableModel;

//! Offline comparison of explicitly assigned, imported accepted-result CSVs.
//! CSV integrity and metadata compatibility do not authenticate native artifacts.
class PiezoComparisonWidget : public QWidget
{
    Q_OBJECT
public:
    enum class Slot { Baseline = 0, Lqr = 1, Mpc = 2 };
    explicit PiezoComparisonWidget(QWidget *parent = nullptr);
    ~PiezoComparisonWidget() override;

    //! Parse and validate a complete replacement before changing any current source.
    bool importCsv(Slot slot, const QString &path, QString *error = nullptr);
    bool canExport() const;
    //! Export every paired raw sample and every original source column, without decimation.
    bool exportCsv(const QString &path, QString *error = nullptr) const;

public slots:
    void requestExport();
    void clearSources();

signals:
    void exportAvailabilityChanged(bool available);

private:
    struct Channel
    {
        QString id;
        int column = -1;
        bool displacement = false;
        QString port;
        QString action;
    };

    struct Source
    {
        QString path;
        QString payloadHash;
        QJsonObject metadata;
        QStringList headers;
        QList<Channel> channels;
        QVector<QVector<double>> columns; // stateSha256 column is stored separately
        QStringList stateHashes;
        bool hasStateHashes = false;
        qsizetype count() const { return columns.isEmpty() ? 0 : columns.first().size(); }
    };
    friend class PiezoComparisonTableModel;
    std::array<std::shared_ptr<const Source>, 3> sources;
    std::array<QLabel *, 3> sourceLabels{};
    SeriesPlotWidget *displacementPlot = nullptr;
    SeriesPlotWidget *voltagePlot = nullptr;
    QComboBox *channelChoice = nullptr;
    QComboBox *actuatorChoice = nullptr;
    QLabel *coverage = nullptr;
    QLabel *diagnostic = nullptr;
    QLabel *cursorLabel = nullptr;
    QTableWidget *metrics = nullptr;
    QTableView *sampleTable = nullptr;
    PiezoComparisonTableModel *tableModel = nullptr;
    QPushButton *exportButton = nullptr;
    QSlider *cursorSlider = nullptr;
    QVector<quint64> displayOrdinals;
    bool linkingCursor = false;
    bool exportAvailable = false;

    static std::shared_ptr<Source> readCsv(const QString &path, QString *error);
    bool compatible(const std::array<std::shared_ptr<const Source>, 3> &candidate,
                    QString *error) const;
    QStringList commonDisplacements(const std::array<std::shared_ptr<const Source>, 3> &candidate) const;
    static QStringList supportedActuators(const Source &source);
    static QPair<int,int> voltageColumns(const Source &source, const QString &port);
    QStringList actuatorPorts() const;
    int channelColumn(int slot, const QString &channelId) const;
    void chooseSource(Slot slot);
    void refreshChoices();
    void refreshView();
    void showCursor(quint64 ordinal);
};

#endif
