#ifndef MODEL_RECORDS_SELECTOR_H
#define MODEL_RECORDS_SELECTOR_H

#include <QWidget>
#include <QAction>
#include <QSpinBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QMap>
#include <QQueue>

#include "model_records_tree.h"
#include "video_settings.h"

class QComboBox;
class QLabel;
class QSlider;
class QDoubleSpinBox;
class QTimer;

class ModelRecordsSelector : public QWidget
{

    Q_OBJECT

    protected:

        //! Play action.
        QAction *playAction;
        //! Record action.
        QAction *recordAction;
        //! Ignore completions and queued advances from an earlier playback.
        quint64 playbackGeneration;
        //! Loads/captures in the current record batch that have not completed.
        uint pendingRecordUpdates;
        //! Mark next record.
        bool markNextIndicator;
        //! Record screenshot indicator.
        bool recordIndicator;
        //! Model records tree.
        ModelRecordsTree *tree;
        //! Start record spin box.
        QSpinBox *startSpin;
        //! End record spin box.
        QSpinBox *endSpin;
        //! Video settings.
        VideoSettings videoSettings;

    private:

        QSlider *frameSlider;
        QLabel *frameStatus;
        QComboBox *playbackSpeed;
        QWidget *rangeControls;
        QAction *detailsAction;
        QList<QAction *> seekActions;
        QWidget *phasePanel;
        QSlider *phaseSlider;
        QLabel *phaseStatus;
        QDoubleSpinBox *phaseAmplitude;
        QComboBox *phaseSpeed;
        QWidget *phaseParameters;
        QWidget *animationProperties = nullptr;
        QLabel *animationSummary = nullptr;
        QComboBox *modeChoice = nullptr;
        QList<uint> listedModes;
        QAction *phasePlayAction;
        QAction *phaseExportAction;
        QTimer *phaseTimer;
        QElapsedTimer phaseClock;
        double phasePosition = 90.0;
        QString phaseModelIdentity;
        QStringList selectedDocuments;
        double phaseFitGain = 1.0;
        double phaseFitAmplitudeM = 0.0;

        //! A modal phase is a display transformation, never a result record.
        bool isModalResult() const;
        //! A single static displacement field can be cycled without loading records.
        bool isStaticDisplacementResult() const;
        void updateModalPhase();
        void stopModalPhase();
        void exportModalCycle();
        void encodeAnimation(const QString &path, const QQueue<QImage> &frames, const VideoSettings &settings);
        QList<uint> frameRecords;
        QPair<QString, quint64> loadedFrameStamp;
        QString loadedFrameFile;
        QString failedFrameIdentity;
        QString failedFrameFile;
        uint activeRecordLoads = 0;
        QMap<uint, QJsonArray> capturedFrames;

        //! Sync timeline positions and metadata with the selected model.
        void updateTimeline();

    public:

        //! Constructor.
        explicit ModelRecordsSelector(QWidget *parent = nullptr);

        //! Hide record-file details for embedding below the results viewport.
        //! The Details action can reveal the tree and recording range on demand.
        void setTimelineOnly(bool enabled);
        QWidget *createAnimationProperties();

    protected:

        //! Pause interactive playback when its result workspace is hidden.
        void hideEvent(QHideEvent *event) override;
        void showEvent(QShowEvent *event) override;

        //! Create animation from screenshots.
        void createAnimation(uint modelID);

        //! Complete one loaded record after its fresh screenshot is saved.
        void finishRecordUpdate(quint64 generation);

        //! Restore controls and invalidate outstanding playback callbacks.
        void stopPlayback(const QString &error = QString());

        //! Wait for the loaded model's next rendered frame before capturing it.
        void onUpdateJobFinished(uint modelID, quint64 generation);

    protected slots:

        //! Record markeded.
        void onRecordMarked(uint modelID, const QString &recordFileName);

        //! On record has finished.
        void onRecordFinished();

        //! Update the start/end record range limits from the tree.
        void updateRecordRange();

        //! Play/Pause.
        void playToggle(bool jumpToFirst = false);

        //! Load next record.
        void loadNextRecord(bool jumpToFirst = false);

        //! On record video toggled.
        void onRecordVideo();

        //! Video recording has finished.
        void onVideoEncodeFinished(QString fileName);

        //! Video recording has failed.
        void onVideoEncodeFailed();

    signals:

        //! Signal to load next record.
        void recordFinished();
    
};

#endif // MODEL_RECORDS_SELECTOR_H
