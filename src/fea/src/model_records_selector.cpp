#include <QAction>
#include <QIcon>
#include <QVBoxLayout>
#include <QToolBar>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLocale>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QTimer>

#include <cmath>

#include <rbl_job_manager.h>
#include <rbl_progress.h>

#include <rml_file_utils.h>

#include "model_records_selector.h"
#include "model_io.h"
#include "application.h"
#include "video_settings_dialog.h"
#include "video_encoder.h"
#include "gl_widget.h"

ModelRecordsSelector::ModelRecordsSelector(QWidget *parent)
    : QWidget(parent)
    , playbackGeneration(0)
    , pendingRecordUpdates(0)
    , markNextIndicator(false)
    , recordIndicator(false)
{
    QVBoxLayout *layout = new QVBoxLayout;
    layout->setSpacing(0);
    layout->setContentsMargins(0,0,0,0);
    this->setLayout(layout);

    this->tree = new ModelRecordsTree;
    layout->addWidget(this->tree);

    QObject::connect(this->tree,
                     &ModelRecordsTree::recordMarked,
                     this,
                     &ModelRecordsSelector::onRecordMarked);

    QToolBar *toolBar = new QToolBar;
    layout->addWidget(toolBar);

    QList<QAction*> actions;

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_first.svg"),tr("First frame"),this));
    QObject::connect(actions.last(), &QAction::triggered, this->tree, &ModelRecordsTree::markFirst);

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_backward.svg"),tr("Previous frame"),this));
    QObject::connect(actions.last(), &QAction::triggered, this->tree, &ModelRecordsTree::markPrevious);

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_play.svg"),tr("Play"),this));
    // Start playback at the selected "From" record (jumpToFirst = true); pausing ignores it.
    QObject::connect(actions.last(), &QAction::triggered, this, [this](){ this->playToggle(true); });
    this->playAction = actions.last();
    this->playAction->setObjectName("resultPlaybackToggle");

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_forward.svg"),tr("Next frame"),this));
    QObject::connect(actions.last(), &QAction::triggered, this->tree, &ModelRecordsTree::markNext);

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_last.svg"),tr("Last frame"),this));
    QObject::connect(actions.last(), &QAction::triggered, this->tree, &ModelRecordsTree::markLast);

    toolBar->addActions(actions);

    QWidget* empty = new QWidget();
    empty->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
    toolBar->addWidget(empty);

    actions.clear();

    actions.append(new QAction(QIcon(":/icons/media/pixmaps/range-play_record.svg"),tr("Record video"),this));
    QObject::connect(actions.last(), &QAction::triggered, this, &ModelRecordsSelector::onRecordVideo);
    this->recordAction = actions.last();
    this->recordAction->setObjectName("resultVideoRecord");

    toolBar->addActions(actions);

    this->frameSlider = new QSlider(Qt::Horizontal, this);
    this->frameSlider->setObjectName("resultFrameSlider");
    this->frameSlider->setAccessibleName(tr("Result frame"));
    this->frameSlider->setTracking(false);
    this->frameSlider->setToolTip(tr("Seek through result files for the selected model"));
    layout->addWidget(this->frameSlider);
    connect(this->frameSlider, &QSlider::valueChanged, this, [this](int position) {
        if (this->frameSlider->isEnabled() && position >= 0 && position < this->frameRecords.size())
            this->tree->markRecord(this->frameRecords.at(position));
    });

    this->frameStatus = new QLabel(this);
    this->frameStatus->setObjectName("resultFrameStatus");
    this->frameStatus->setContentsMargins(4, 0, 4, 0);
    this->frameStatus->setWordWrap(true);
    layout->addWidget(this->frameStatus);

    QToolBar *rangeToolBar = new QToolBar;
    layout->addWidget(rangeToolBar);

    this->startSpin = new QSpinBox;
    this->startSpin->setMinimum(1);
    this->startSpin->setMaximum(1);
    this->startSpin->setPrefix(tr("From") + " ");
    this->startSpin->setToolTip(tr("First record to play / record"));
    rangeToolBar->addWidget(this->startSpin);

    this->endSpin = new QSpinBox;
    this->endSpin->setMinimum(1);
    this->endSpin->setMaximum(1);
    this->endSpin->setPrefix(tr("To") + " ");
    this->endSpin->setToolTip(tr("Last record to play / record"));
    rangeToolBar->addWidget(this->endSpin);

    this->playbackSpeed = new QComboBox(this);
    this->playbackSpeed->setObjectName("resultPlaybackSpeed");
    this->playbackSpeed->setAccessibleName(tr("Playback speed"));
    this->playbackSpeed->setToolTip(tr("Display speed in frames per second. Physical time and video encoding settings are independent."));
    for (int framesPerSecond : {1, 2, 5, 10})
        this->playbackSpeed->addItem(tr("%1 fps").arg(framesPerSecond), 1000 / framesPerSecond);
    rangeToolBar->addWidget(this->playbackSpeed);

    // Keep the end record at or after the start record.
    QObject::connect(this->startSpin,
                     QOverload<int>::of(&QSpinBox::valueChanged),
                     this->endSpin,
                     &QSpinBox::setMinimum);

    // Highlight the records inside the from-to range as it changes.
    auto highlightRange = [this](){
        this->tree->setHighlightRange(uint(this->startSpin->value()),uint(this->endSpin->value()));
    };
    QObject::connect(this->startSpin,QOverload<int>::of(&QSpinBox::valueChanged),this,highlightRange);
    QObject::connect(this->endSpin,QOverload<int>::of(&QSpinBox::valueChanged),this,highlightRange);

    // Range set from the tree's context menu.
    QObject::connect(this->tree,
                     &ModelRecordsTree::setFromRequested,
                     this,
                     [this](uint recordNumber){ this->startSpin->setValue(int(recordNumber)); });
    QObject::connect(this->tree,
                     &ModelRecordsTree::setToRequested,
                     this,
                     [this](uint recordNumber){ this->endSpin->setValue(int(recordNumber)); });
    QObject::connect(this->tree,
                     &ModelRecordsTree::setRangeRequested,
                     this,
                     [this](uint first, uint last){
                         this->startSpin->setValue(int(first));
                         this->endSpin->setValue(int(last));
                     });

    QObject::connect(this->tree,
                     &ModelRecordsTree::recordCountChanged,
                     this,
                     &ModelRecordsSelector::updateRecordRange);
    this->updateRecordRange();
    highlightRange();

    QObject::connect(this,&ModelRecordsSelector::recordFinished,this,&ModelRecordsSelector::onRecordFinished);
}

void ModelRecordsSelector::createAnimation(uint modelID)
{
    Model &rModel = Application::instance()->getSession()->getModel(modelID);
    std::vector<double> &rTimes = rModel.getTimeSolver().getTimes();
    QList<QString> imageFileNames;

    uint firstRecord = uint(this->startSpin->value());
    uint lastRecord = uint(this->endSpin->value());

    for (uint j=0;j<rTimes.size();j++)
    {
        uint recordNumber = j+1;
        // Only encode the records that were just played/recorded, i.e. those
        // inside the selected from-to range.  Screen-shots left over from earlier
        // recordings also exist on disk and must be skipped.
        if (recordNumber < firstRecord || recordNumber > lastRecord)
        {
            continue;
        }

        QString recordFileName(RFileUtils::getFileNameWithTimeStep(rModel.getFileName(),recordNumber));
        QString imageFileName(RFileUtils::getFileNameWithTimeStep(rModel.buildScreenShotFileName(),recordNumber));
        if (RFileUtils::fileExists(recordFileName) && RFileUtils::fileExists(imageFileName))
        {
            imageFileNames.append(imageFileName);
        }
    }

    if (imageFileNames.size() <= 0)
    {
        return;
    }

    try
    {
        QQueue<QImage> imageQueue;

        uint cnt=0;
        foreach (const QString &imageFileName, imageFileNames)
        {
            RLogger::info("Adding image file \'%s\'\n",imageFileName.toUtf8().constData());

            QImage image;
            if (!image.load(imageFileName))
            {
                RLogger::error("Failed to load image file \'%s\'\n",imageFileName.toUtf8().constData());
                return;
            }

            for (uint i=0;i<this->videoSettings.getFpi();i++)
            {
                imageQueue.enqueue(image);
            }
            RProgressPrint(cnt++,imageFileNames.size());
        }

        VideoEncoder *videoEncoder = new VideoEncoder(rModel.buildAnimationFileName(),imageQueue,this->videoSettings,this);
        QObject::connect(videoEncoder,&VideoEncoder::finished,this,&ModelRecordsSelector::onVideoEncodeFinished);
        QObject::connect(videoEncoder,&VideoEncoder::finished,videoEncoder,&QObject::deleteLater);
        QObject::connect(videoEncoder,&VideoEncoder::failed,this,&ModelRecordsSelector::onVideoEncodeFailed);
        QObject::connect(videoEncoder,&VideoEncoder::failed,videoEncoder,&QObject::deleteLater);
    }
    catch (const RError &rError)
    {
        RLogger::error("Failed to create animation file:  %s\n", rError.getMessage().toUtf8().constData());
        return;
    }
}

void ModelRecordsSelector::onRecordMarked(uint modelID, const QString &recordFileName)
{
    RLogger::info("Selected record: \'%s\'\n", recordFileName.toUtf8().constData());

    auto *session = Application::instance()->getSession();
    const QString modelIdentity = session->modelCommandStamp(modelID).first;
    RJob *updateJob = new ModelIO(MODEL_IO_UPDATE, recordFileName, &session->getModel(modelID));
    const quint64 generation = this->playbackGeneration;
    ++this->pendingRecordUpdates;
    ++this->activeRecordLoads;
    this->loadedFrameStamp = {};
    this->loadedFrameFile.clear();
    this->failedFrameIdentity.clear();
    this->failedFrameFile.clear();
    this->updateTimeline();

    QObject::connect(updateJob,
                     &RJob::finished,
                     this,
                     [this, session, modelIdentity, recordFileName, generation]() {
        --this->activeRecordLoads;
        if (generation != this->playbackGeneration)
        {
            this->updateTimeline();
            return;
        }
        const uint currentID = session->findModelByCommandIdentity(modelIdentity);
        if (currentID == RConstants::eod)
        {
            this->stopPlayback(tr("The result model closed while its frame was loading."));
            return;
        }
        if (session->getModel(currentID).getFileName() == recordFileName)
        {
            this->loadedFrameStamp = session->modelCommandStamp(currentID);
            this->loadedFrameFile = recordFileName;
        }
        this->onUpdateJobFinished(currentID, generation);
    });
    QObject::connect(updateJob, &RJob::failed, this, [this, modelIdentity, recordFileName, generation]() {
        --this->activeRecordLoads;
        if (generation == this->playbackGeneration)
        {
            this->failedFrameIdentity = modelIdentity;
            this->failedFrameFile = recordFileName;
            this->stopPlayback(tr("The selected result record could not be loaded."));
        }
        else
            this->updateTimeline();
    });

    RJobManager::getInstance().submit(updateJob);
}

void ModelRecordsSelector::onRecordFinished()
{
    const quint64 generation = this->playbackGeneration;
    QTimer::singleShot(this->recordIndicator ? 0 : this->playbackSpeed->currentData().toInt(), this, [this, generation]() {
        if (generation == this->playbackGeneration && this->markNextIndicator)
            this->loadNextRecord();
    });
}

void ModelRecordsSelector::finishRecordUpdate(quint64 generation)
{
    if (generation != this->playbackGeneration || this->pendingRecordUpdates == 0)
        return;
    --this->pendingRecordUpdates;
    this->updateTimeline();
    if (this->pendingRecordUpdates == 0 && this->markNextIndicator)
        emit this->recordFinished();
}

void ModelRecordsSelector::stopPlayback(const QString &error)
{
    if (!error.isEmpty())
        RLogger::error("Playback/recording stopped: %s\n", error.toUtf8().constData());
    ++this->playbackGeneration;
    this->pendingRecordUpdates = 0;
    this->markNextIndicator = false;
    this->recordIndicator = false;
    this->tree->setEnabled(true);
    this->playAction->setIcon(QIcon(":/icons/media/pixmaps/range-play_play.svg"));
    this->playAction->setText(tr("Play"));
    Application::instance()->getMainWindow()->progressAutoHideEnable();
    this->updateTimeline();
}

void ModelRecordsSelector::onUpdateJobFinished(uint modelID, quint64 generation)
{
    if (generation != this->playbackGeneration)
        return;
    if (!this->recordIndicator)
    {
        this->finishRecordUpdate(generation);
        return;
    }

    auto *session = Application::instance()->getSession();
    GLWidget *view = nullptr;
    for (auto *candidate : Application::instance()->getMainWindow()->findChildren<GLWidget *>())
        if (candidate->getModelID() == modelID) { view = candidate; break; }
    if (!view)
    {
        this->stopPlayback(tr("No model view is available for the loaded result record."));
        return;
    }
    const auto stamp = session->modelCommandStamp(modelID);
    const QString fileName = session->getModel(modelID).buildScreenShotFileName();
    // A stale image must never make a failed capture look successful.
    if (QFileInfo::exists(fileName) && !QFile::remove(fileName))
    {
        this->stopPlayback(tr("The previous screenshot could not be replaced: %1").arg(fileName));
        return;
    }

    auto *capture = new QObject(this);
    auto *timeout = new QTimer(capture);
    timeout->setObjectName(QStringLiteral("recordFrameTimeout"));
    timeout->setSingleShot(true);
    const auto failed = [this, capture, generation](const QString &error) {
        capture->deleteLater();
        if (generation == this->playbackGeneration) this->stopPlayback(error);
    };
    QObject::connect(timeout, &QTimer::timeout, capture, [failed]() {
        failed(tr("Timed out waiting for the loaded result record to be rendered; no video was encoded."));
    });
    QObject::connect(view, &QObject::destroyed, capture, [failed]() {
        failed(tr("The model view closed before its result frame was captured."));
    });
    QObject::connect(view, &QOpenGLWidget::frameSwapped, capture,
        [this, capture, timeout, modelID, generation, stamp, fileName]() {
            timeout->stop();
            capture->deleteLater();
            if (generation != this->playbackGeneration) return;
            auto *currentSession = Application::instance()->getSession();
            if (currentSession->findModelByCommandIdentity(stamp.first) != modelID
                || currentSession->modelCommandStamp(modelID) != stamp)
            {
                this->stopPlayback(tr("The model changed before its result frame was captured."));
                return;
            }
            // This GUI-thread signal returns after the image save. Only advance
            // once a newly rendered, newly saved image can actually be read.
            currentSession->setTakeScreenShot(modelID, fileName, false);
            if (QImage(fileName).isNull())
            {
                this->stopPlayback(tr("The result screenshot could not be saved: %1").arg(fileName));
                return;
            }
            this->finishRecordUpdate(generation);
        }, Qt::SingleShotConnection);
    timeout->start(10000);
    view->update();
}

void ModelRecordsSelector::updateRecordRange()
{
    // Record numbers can be sparse (e.g. 2,10,...,102), so the spin boxes range
    // over the actual first/last record numbers rather than a 1..N count.
    uint first = this->tree->getFirstRecordNumber();
    uint last = this->tree->getLastRecordNumber();
    if (last < first || last < 1)
    {
        first = 1;
        last = 1;
    }

    // Preserve a full-range end selection so the default keeps playing through
    // to the last record as records are added.
    bool endWasFull = (this->endSpin->value() >= this->endSpin->maximum());

    this->startSpin->setRange(int(first),int(last));
    this->endSpin->setMaximum(int(last));
    this->endSpin->setMinimum(this->startSpin->value());

    if (endWasFull)
    {
        this->endSpin->setValue(int(last));
    }
    this->updateTimeline();
}

void ModelRecordsSelector::updateTimeline()
{
    const bool loading = this->activeRecordLoads != 0;
    this->playAction->setEnabled(this->markNextIndicator || !loading);
    this->recordAction->setEnabled(!this->markNextIndicator && !loading);

    const auto *session = Application::instance()->getSession();
    const QList<uint> selectedModels = session->getSelectedModelIDs();
    this->frameRecords.clear();
    if (selectedModels.size() == 1)
        this->frameRecords = this->tree->getRecordNumbers(selectedModels.first());

    const QSignalBlocker blocker(this->frameSlider);
    this->frameSlider->setRange(0, qMax(0, int(this->frameRecords.size()) - 1));
    this->frameSlider->setEnabled(this->frameRecords.size() > 1 &&
                                  !this->markNextIndicator && !loading);
    if (this->frameRecords.isEmpty())
    {
        this->frameStatus->setText(selectedModels.size() == 1
                                  ? tr("No result frames available")
                                  : tr("Select one model to use the frame timeline"));
        return;
    }

    const uint record = this->tree->getMarkedRecordNumber();
    const qsizetype position = this->frameRecords.indexOf(record);
    this->frameSlider->setValue(position < 0 ? 0 : int(position));
    if (position < 0)
    {
        this->frameStatus->setText(tr("%1 frames available").arg(this->frameRecords.size()));
        return;
    }
    QString status = tr("Frame %1 / %2 · Record %3").arg(position + 1).arg(this->frameRecords.size()).arg(record);
    const uint modelID = selectedModels.first();
    const auto &model = session->getModel(modelID);
    const auto &time = model.getTimeSolver();
    const auto &mode = model.getProblemSetup().getModalSetup();
    const auto stamp = session->modelCommandStamp(modelID);
    const QString recordFileName = RFileUtils::getFileNameWithTimeStep(model.getFileName(), record);
    if (loading)
        status += tr(" · Loading");
    else if (this->failedFrameIdentity == stamp.first && this->failedFrameFile == recordFileName)
        status += tr(" · Load failed");
    else if (this->loadedFrameStamp == stamp && this->loadedFrameFile == recordFileName)
    {
        status += tr(" · Loaded");
        if (time.getEnabled() && time.getCurrentTimeStep() == record - 1 && std::isfinite(time.getComputedTime()))
            status += tr(" · Time %1 s").arg(QLocale().toString(time.getComputedTime(), 'g', 9));
        else if (!time.getEnabled() && (model.getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_STRESS_MODAL)
                 && mode.getMode() == record - 1)
            status += tr(" · Mode %1 (%2 Hz)").arg(record).arg(QLocale().toString(mode.getFrequency(), 'g', 9));
    }
    else
        status += tr(" · Selected");
    this->frameStatus->setText(status);
}

void ModelRecordsSelector::playToggle(bool jumpToFirst)
{
    if (!this->markNextIndicator)
    {
        if (this->activeRecordLoads != 0 ||
            !this->tree->getRecordCountInRange(uint(this->startSpin->value()), uint(this->endSpin->value())))
            return;
        ++this->playbackGeneration;
        this->pendingRecordUpdates = 0;
        this->markNextIndicator = true;
        this->tree->setEnabled(false);
        Application::instance()->getMainWindow()->progressAutoHideDisable();
        this->playAction->setIcon(QIcon(":/icons/media/pixmaps/range-play_pause.svg"));
        this->playAction->setText(tr("Pause"));

        this->updateTimeline();
        this->loadNextRecord(jumpToFirst);
    }
    else
    {
        this->stopPlayback();
    }
}

void ModelRecordsSelector::loadNextRecord(bool jumpToFirst)
{
    // Stop when there is no next record, or advancing would step past the "To"
    // record.  Checking the next record (rather than the current one) avoids
    // loading the record just beyond the end of the range.
    uint nextRecordNumber = this->tree->getNextRecordNumber();
    if (!jumpToFirst && (nextRecordNumber == 0 ||
                         nextRecordNumber > uint(this->endSpin->value()) ||
                         !this->markNextIndicator))
    {
        if (this->recordIndicator)
        {
            QList<uint> selectedModelIDs = Application::instance()->getSession()->getSelectedModelIDs();
            for (int i=0;i<selectedModelIDs.size();i++)
            {
                RProgressInitialize("Creating a video file");
                this->createAnimation(selectedModelIDs.at(i));
                RProgressFinalize();
            }
        }
        this->stopPlayback();
    }
    else
    {
        if (jumpToFirst)
        {
            this->tree->markRecord(uint(this->startSpin->value()));
        }
        else
        {
            this->tree->markNext();
        }
    }
}

void ModelRecordsSelector::onRecordVideo()
{
    if (this->markNextIndicator || this->activeRecordLoads != 0)
        return;
    uint numberOfRecords = this->tree->getRecordCountInRange(uint(this->startSpin->value()),
                                                             uint(this->endSpin->value()));
    if (numberOfRecords == 0)
        return;
    VideoSettingsDialog videoSettingsDialog(this->videoSettings,numberOfRecords);
    if (videoSettingsDialog.exec() == QDialog::Accepted && !this->markNextIndicator &&
        this->activeRecordLoads == 0 &&
        this->tree->getRecordCountInRange(uint(this->startSpin->value()), uint(this->endSpin->value())) != 0)
    {
        this->videoSettings = videoSettingsDialog.getVideoSettings();
        this->recordIndicator = true;
        this->playToggle(true);
    }
}

void ModelRecordsSelector::onVideoEncodeFinished(QString fileName)
{
    RLogger::info("Video has been successfully encoded (file: \"%s\").\n",fileName.toUtf8().constData());
}

void ModelRecordsSelector::onVideoEncodeFailed()
{
    RLogger::error("Video encoding has failed.\n");
}
