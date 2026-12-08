#include <QAction>
#include <QIcon>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QToolBar>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLocale>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QDoubleSpinBox>
#include <QHideEvent>
#include <QFileDialog>
#include <QPointer>
#include <QProgressDialog>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <algorithm>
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

    for (auto *action : actions)
        if (action != this->playAction) this->seekActions.append(action);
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
    this->frameStatus->setTextFormat(Qt::PlainText);
    layout->addWidget(this->frameStatus);

    this->phasePanel = new QWidget(this);
    this->phasePanel->setObjectName("modalPhasePanel");
    auto *phaseLayout = new QVBoxLayout(this->phasePanel);
    phaseLayout->setContentsMargins(0, 0, 0, 0);
    phaseLayout->setSpacing(2);
    auto *phaseTools = new QToolBar(this->phasePanel);
    phaseLayout->addWidget(phaseTools);
    this->phasePlayAction = phaseTools->addAction(tr("Play phase"));
    this->phasePlayAction->setObjectName("modalPhasePlay");
    auto *previousPhase = phaseTools->addAction(tr("−1°"));
    previousPhase->setToolTip(tr("Step modal phase back one degree"));
    auto *nextPhase = phaseTools->addAction(tr("+1°"));
    nextPhase->setToolTip(tr("Step modal phase forward one degree"));
    auto *phaseExport = phaseTools->addAction(tr("Export cycle…"));
    phaseExport->setObjectName("modalPhaseExport");
    this->phaseExportAction = phaseExport;
    connect(phaseExport,&QAction::triggered,this,&ModelRecordsSelector::exportModalCycle);
    this->phaseStatus = new QLabel(this->phasePanel);
    phaseTools->addWidget(this->phaseStatus);
    this->phaseSlider = new QSlider(Qt::Horizontal, this->phasePanel);
    this->phaseSlider->setObjectName("modalPhaseSlider");
    this->phaseSlider->setAccessibleName(tr("Modal phase in degrees"));
    this->phaseSlider->setRange(0, 360);
    this->phaseSlider->setValue(90);
    phaseLayout->addWidget(this->phaseSlider);
    this->phaseParameters = new QWidget(this->phasePanel);
    auto *phaseSettings = new QFormLayout(this->phaseParameters);
    phaseSettings->setContentsMargins(4,2,4,2);
    phaseSettings->setRowWrapPolicy(QFormLayout::WrapLongRows);
    phaseLayout->addWidget(this->phaseParameters);
    this->phaseAmplitude = new QDoubleSpinBox(this->phaseParameters);
    this->phaseAmplitude->setObjectName("modalPhaseAmplitude");
    this->phaseAmplitude->setRange(0.01, 1000.0);
    this->phaseAmplitude->setValue(1.0);
    this->phaseAmplitude->setKeyboardTracking(false);
    this->phaseAmplitude->setToolTip(tr("Multiplier of the fitted display amplitude. Computed modal values stay unchanged."));
    phaseSettings->addRow(tr("Amplitude ×"),this->phaseAmplitude);
    this->phaseSpeed = new QComboBox(this->phaseParameters);
    this->phaseSpeed->setObjectName("modalPhaseSpeed");
    for (double rate : {0.25, 0.5, 1.0, 2.0})
        this->phaseSpeed->addItem(tr("%1 cycles/s").arg(rate), rate);
    phaseSettings->addRow(tr("Playback rate"),this->phaseSpeed);
    this->phaseTimer = new QTimer(this);
    this->phaseTimer->setInterval(20);
    connect(this->phaseTimer, &QTimer::timeout, this, [this] {
        if ((!this->isModalResult() && !this->isStaticDisplacementResult()) || this->activeRecordLoads != 0) { this->stopModalPhase(); return; }
        const double elapsed = this->phaseClock.restart() / 1000.0;
        this->phasePosition = std::fmod(this->phasePosition + 360.0 * elapsed * this->phaseSpeed->currentData().toDouble(), 360.0);
        this->phaseSlider->setValue(qRound(this->phasePosition) % 360);
    });
    connect(this->phasePlayAction, &QAction::triggered, this, [this] {
        if (this->phaseTimer->isActive()) this->stopModalPhase();
        else if ((this->isModalResult() || this->isStaticDisplacementResult()) && this->activeRecordLoads == 0)
        {
            this->phasePosition = this->phaseSlider->value();
            this->phaseClock.start();
            this->phaseTimer->start();
            this->phasePlayAction->setText(this->isStaticDisplacementResult() ? tr("Pause deformation") : tr("Pause phase"));
        }
    });
    connect(previousPhase, &QAction::triggered, this, [this] {
        this->stopModalPhase();
        this->phaseSlider->setValue((this->phaseSlider->value() + 359) % 360);
    });
    connect(nextPhase, &QAction::triggered, this, [this] {
        this->stopModalPhase();
        this->phaseSlider->setValue((this->phaseSlider->value() + 1) % 360);
    });
    connect(this->phaseSlider, &QSlider::sliderPressed, this, &ModelRecordsSelector::stopModalPhase);
    connect(this->phaseSlider, &QSlider::valueChanged, this, [this] { this->updateModalPhase(); });
    connect(this->phaseAmplitude, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this] { this->updateModalPhase(); });
    layout->addWidget(this->phasePanel);

    this->detailsAction = toolBar->addAction(tr("Details"));
    this->detailsAction->setObjectName("resultTimelineDetails");
    this->detailsAction->setCheckable(true);
    this->detailsAction->setChecked(true);
    this->detailsAction->setToolTip(tr("Show result files and the recording range"));
    auto *rangeToolBar = new QToolBar;
    this->rangeControls = rangeToolBar;
    layout->addWidget(rangeToolBar);
    connect(this->detailsAction, &QAction::toggled, this, [this](bool visible) {
        this->tree->setVisible(visible);
        this->rangeControls->setVisible(visible);
    });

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
    auto *session = Application::instance()->getSession();
    const auto documentSelection = [session] {
        QStringList documents;
        for (const uint id : session->getSelectedModelIDs())
            documents.append(session->modelCommandStamp(id).first);
        return documents;
    };
    this->selectedDocuments = documentSelection();
    connect(session, &Session::modelSelectionChanged, this, [this, documentSelection] {
        // A queued next-frame callback must never advance a newly selected model.
        const auto current = documentSelection();
        if (current == this->selectedDocuments) return;
        this->selectedDocuments = current;
        this->stopModalPhase();
        this->stopPlayback();
    });
}

bool ModelRecordsSelector::isModalResult() const
{
    const auto *session = Application::instance()->getSession();
    const auto selected = session->getSelectedModelIDs();
    if (selected.size() != 1) return false;
    const auto &model = session->getModel(selected.first());
    const uint variable = model.findVariable(R_VARIABLE_DISPLACEMENT);
    return !model.getTimeSolver().getEnabled()
        && (model.getProblemTaskTree().getProblemTypeMask() & R_PROBLEM_STRESS_MODAL)
        && variable < model.getNVariables() && model.getVariable(variable).getNVectors() == 3
        && model.getVariable(variable).getNValues() > 0;
}

void ModelRecordsSelector::stopModalPhase()
{
    this->phaseTimer->stop();
    this->phasePlayAction->setText(this->isStaticDisplacementResult() ? tr("Play deformation") : tr("Play phase"));
}

bool ModelRecordsSelector::isStaticDisplacementResult() const
{
    const auto *session = Application::instance()->getSession();
    const auto selected = session->getSelectedModelIDs();
    if (selected.size() != 1) return false;
    const auto &model = session->getModel(selected.first());
    const uint position = model.findVariable(R_VARIABLE_DISPLACEMENT);
    return !model.getTimeSolver().getEnabled()
        && model.getProblemTaskTree().getProblemTypeMask() == R_PROBLEM_STRESS
        && position < model.getNVariables()
        && model.getVariable(position).getApplyType() == R_VARIABLE_APPLY_NODE
        && model.getVariable(position).getNVectors() == 3
        && model.getVariable(position).getNValues() == model.getNNodes()
        && model.getNNodes() > 0
        && this->tree->getRecordNumbers(selected.first()).size() <= 1;
}

void ModelRecordsSelector::updateModalPhase()
{
    const bool modal = this->isModalResult();
    const bool staticField = this->isStaticDisplacementResult();
    const bool phaseAvailable = modal || staticField;
    const auto *session = Application::instance()->getSession();
    const auto selected = session->getSelectedModelIDs();
    const QString identity = phaseAvailable && isVisible() ? session->modelCommandStamp(selected.first()).first : QString();
    if (identity != this->phaseModelIdentity || !isVisible())
    {
        this->stopModalPhase();
        // Restore the committed display state before switching or leaving Animation.
        for (auto *view : window()->findChildren<GLWidget *>())
        {
            view->setStaticDisplacementMultiplier(std::nullopt);
            view->setModalDisplacementMultiplier(std::nullopt);
        }
        const bool changed = identity != this->phaseModelIdentity;
        this->phaseModelIdentity = identity;
        if (changed && phaseAvailable)
        {
            const QSignalBlocker blocker(this->phaseSlider);
            this->phaseSlider->setValue(staticField ? 180 : 90);
            if (staticField)
            {
                // A scale of one can make structural displacements subpixel.
                // Give the playback its own initial amplitude, based on model size.
                const auto &model = session->getModel(selected.first());
                const auto &displacement = model.getVariable(model.findVariable(R_VARIABLE_DISPLACEMENT));
                const double peak = displacement.getMaxValue() * std::fabs(displacement.getVariableData().getScale());
                double xmin, xmax, ymin, ymax, zmin, zmax;
                model.findNodeLimits(xmin, xmax, ymin, ymax, zmin, zmax);
                const double extent = std::max({xmax - xmin, ymax - ymin, zmax - zmin});
                const QSignalBlocker blockAmplitude(this->phaseAmplitude);
                this->phaseAmplitude->setValue(std::isfinite(peak) && peak > 0
                    ? qBound(this->phaseAmplitude->minimum(), 0.05 * extent / peak, this->phaseAmplitude->maximum()) : 1.0);
            }
        }
    }
    this->phasePanel->setVisible(phaseAvailable);
    this->phaseParameters->setVisible(phaseAvailable);
    this->phasePanel->setEnabled(phaseAvailable && this->activeRecordLoads == 0);
    this->phaseParameters->setEnabled(phaseAvailable && this->activeRecordLoads == 0);
    this->phaseExportAction->setVisible(modal);
    this->phaseSlider->setAccessibleName(staticField ? tr("Static deformation phase in degrees") : tr("Modal phase in degrees"));
    this->phaseAmplitude->setToolTip(staticField
        ? tr("Multiplier of the committed deformation scale. Playback varies from undeformed to this scale; results stay unchanged.")
        : tr("Multiplier of the fitted display amplitude. Computed modal values stay unchanged."));
    if (!phaseAvailable || !isVisible()) { this->stopModalPhase(); return; }
    const double phase = this->phaseSlider->value();
    const double amplitude = this->phaseAmplitude->value();
    const double angle = phase * std::acos(-1.0) / 180.0;
    const double factor = staticField ? 0.5 * (1.0 - std::cos(angle)) : std::sin(angle);
    const double multiplier = (staticField ? 1.0 : this->phaseFitGain) * amplitude * factor;
    if (staticField)
    {
        const auto &model = session->getModel(selected.first());
        const auto &variable = model.getVariable(model.findVariable(R_VARIABLE_DISPLACEMENT));
        this->phaseStatus->setText(tr(" Phase %1° · Deformation scale ×%2 (display only)")
            .arg(int(phase)).arg(QLocale().toString(variable.getVariableData().getScale() * multiplier, 'g', 5)));
    }
    else
        this->phaseStatus->setText(tr(" Phase %1° · Display amplitude %2 mm")
            .arg(int(phase)).arg(QLocale().toString(1000.0 * this->phaseFitAmplitudeM * amplitude, 'g', 4)));
    for (auto *view : window()->findChildren<GLWidget *>())
        if (view->getModelID() == selected.first())
        {
            if (staticField) view->setStaticDisplacementMultiplier(multiplier);
            else view->setModalDisplacementMultiplier(multiplier);
        }
}

void ModelRecordsSelector::setTimelineOnly(bool enabled)
{
    this->detailsAction->setChecked(!enabled);
    this->tree->setVisible(!enabled);
    this->rangeControls->setVisible(!enabled);
    this->setSizePolicy(QSizePolicy::Preferred,
                        enabled ? QSizePolicy::Maximum : QSizePolicy::Preferred);
}

QWidget *ModelRecordsSelector::createAnimationProperties()
{
    if (this->animationProperties) return this->animationProperties;
    this->animationProperties = new QWidget(this);
    auto *layout = new QVBoxLayout(this->animationProperties);
    auto *form = new QFormLayout;
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    this->modeChoice = new QComboBox(this->animationProperties);
    this->modeChoice->setAccessibleName(tr("Result record"));
    form->addRow(tr("Result record"),this->modeChoice);
    connect(this->modeChoice,&QComboBox::activated,this,[this](int index) {
        const auto number = this->modeChoice->itemData(index).toUInt();
        if (number && this->activeRecordLoads == 0 && !this->markNextIndicator)
            this->tree->markRecord(number);
    });
    this->animationSummary = new QLabel(this->animationProperties);
    this->animationSummary->setTextFormat(Qt::PlainText);
    this->animationSummary->setWordWrap(true);
    layout->addLayout(form);
    layout->addWidget(this->animationSummary);
    layout->addWidget(this->phaseParameters);
    layout->addStretch();
    this->updateTimeline();
    return this->animationProperties;
}

void ModelRecordsSelector::hideEvent(QHideEvent *event)
{
    this->stopModalPhase();
    // A recording batch must finish its frame-swapped/screenshot handshake;
    // hiding or moving its controls must not invalidate that capture pipeline.
    if (this->markNextIndicator && !this->recordIndicator) this->stopPlayback();
    for (auto *view : window()->findChildren<GLWidget *>())
    {
        view->setStaticDisplacementMultiplier(std::nullopt);
        view->setModalDisplacementMultiplier(std::nullopt);
    }
    QWidget::hideEvent(event);
}

void ModelRecordsSelector::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (this->isStaticDisplacementResult()) this->phaseModelIdentity.clear();
    this->updateTimeline();
}

void ModelRecordsSelector::exportModalCycle()
{
    if (!this->isModalResult() || this->activeRecordLoads != 0) return;
    this->stopModalPhase();
    auto *session = Application::instance()->getSession();
    const uint modelId = session->getSelectedModelIDs().first();
    const auto stamp = session->modelCommandStamp(modelId);
    const QString path = QFileDialog::getSaveFileName(this,tr("Export modal cycle"),
        session->getModel(modelId).buildAnimationFileName(),tr("MP4 video (*.mp4)"));
    if (path.isEmpty()) return;
    if (!this->isModalResult() || session->getSelectedModelIDs().first() != modelId ||
        session->modelCommandStamp(modelId) != stamp) return;

    QPointer<GLWidget> view;
    for (auto *candidate : window()->findChildren<GLWidget *>())
        if (candidate->getModelID() == modelId) { view = candidate; break; }
    if (!view || !view->isValid() || !view->isVisible()) return;

    const QString output = path.endsWith(".mp4",Qt::CaseInsensitive) ? path : path + ".mp4";
    QTemporaryDir pngDirectory(output + ".frames-XXXXXX");
    if (!pngDirectory.isValid())
    {
        RLogger::error("Could not create the modal PNG frame directory.\n");
        return;
    }
    constexpr int frameCount = 30;
    VideoSettings settings;
    // Prefer a constant-cadence codec here. Some Qt H.264 encoders reorder
    // packets and overstate the duration of the last sample in short clips.
    QMediaFormat fixedCadence(QMediaFormat::MPEG4);
    fixedCadence.setVideoCodec(QMediaFormat::VideoCodec::MPEG4);
    if (fixedCadence.isSupported(QMediaFormat::Encode))
        settings.setVideoCodec(QMediaFormat::VideoCodec::MPEG4);
    QProgressDialog progress(tr("Rendering the modal cycle…"),tr("Cancel"),0,frameCount,window());
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    const int original = this->phaseSlider->value();
    const auto restore = qScopeGuard([this, original] { this->phaseSlider->setValue(original); });
    QQueue<QImage> images;
    QJsonArray frames;
    for (int index = 0; index < frameCount; ++index)
    {
        progress.setValue(index);
        if (progress.wasCanceled() || !view || !view->isValid() ||
            session->getSelectedModelIDs() != QList<uint>{modelId} ||
            session->modelCommandStamp(modelId) != stamp)
            return;
        const int phase = index * 360 / frameCount;
        this->phaseSlider->setValue(phase);
        const QString file = QString("phase-%1.png").arg(phase,3,10,QChar('0'));
        const QImage image = view->grabFramebuffer();
        if (image.isNull() || !image.save(pngDirectory.filePath(file)))
        {
            RLogger::error("A modal image could not be rendered and saved.\n");
            return;
        }
        images.enqueue(image);
        frames.append(QJsonObject{{"phaseDegrees",phase},{"image",file}});
    }
    progress.setValue(frameCount);
    if (!view || session->getSelectedModelIDs() != QList<uint>{modelId}
        || session->modelCommandStamp(modelId) != stamp) return;
    QSaveFile manifest(pngDirectory.filePath("frames.json"));
    const auto &model = session->getModel(modelId);
    const auto &mode = model.getProblemSetup().getModalSetup();
    const auto bytes = QJsonDocument(QJsonObject{
        {"format","range.modal-phase-frames/v1"},
        {"source",QFileInfo(model.getFileName()).fileName()},
        {"mode",int(mode.getMode()) + 1},
        {"frequencyHz",mode.getFrequency()},
        {"displayAmplitudeM",this->phaseFitAmplitudeM * this->phaseAmplitude->value()},
        {"fps",int(settings.getFps())},{"frames",frames}}).toJson();
    if (!manifest.open(QIODevice::WriteOnly) || manifest.write(bytes) != bytes.size() || !manifest.commit())
    {
        RLogger::error("The modal animation frame list could not be saved.\n");
        return;
    }
    pngDirectory.setAutoRemove(false);
    RLogger::info("Modal animation PNG frames saved in '%s'.\n",pngDirectory.path().toUtf8().constData());
    this->encodeAnimation(output,images,settings);
}

void ModelRecordsSelector::encodeAnimation(const QString &path, const QQueue<QImage> &frames, const VideoSettings &settings)
{
    auto *encoder = new VideoEncoder(path,frames,settings,this);
    connect(encoder,&VideoEncoder::finished,this,&ModelRecordsSelector::onVideoEncodeFinished);
    connect(encoder,&VideoEncoder::failed,this,&ModelRecordsSelector::onVideoEncodeFailed);
    connect(encoder,&VideoEncoder::finished,encoder,&QObject::deleteLater);
    connect(encoder,&VideoEncoder::failed,encoder,&QObject::deleteLater);
}

void ModelRecordsSelector::createAnimation(uint modelID)
{
    const auto &model = Application::instance()->getSession()->getModel(modelID);
    const auto frames = this->capturedFrames.take(modelID);
    if (frames.isEmpty()) return;

    const QString output = model.buildAnimationFileName();
    QSaveFile receipt(output + ".frames.json");
    const QJsonObject manifest{
        {"format", "range.animation-frames/v1"},
        {"fps", int(this->videoSettings.getFps())},
        {"framesPerRecord", int(this->videoSettings.getFpi())},
        {"frames", frames}};
    const auto contents = QJsonDocument(manifest).toJson();
    if (!receipt.open(QIODevice::WriteOnly) || receipt.write(contents) != contents.size() || !receipt.commit())
    {
        RLogger::error("Failed to save the animation frame list: %s\n", receipt.errorString().toUtf8().constData());
        return;
    }

    try
    {
        QQueue<QImage> imageQueue;
        uint count = 0;
        const QDir directory = QFileInfo(output).dir();
        for (const auto &entry : frames)
        {
            const QString fileName = directory.filePath(entry.toObject().value("image").toString());
            const QImage image(fileName);
            if (image.isNull())
            {
                RLogger::error("Failed to load image file '%s'\n",fileName.toUtf8().constData());
                return;
            }

            for (uint i = 0; i < this->videoSettings.getFpi(); ++i)
                imageQueue.enqueue(image);
            RProgressPrint(count++,frames.size());
        }

        this->encodeAnimation(output,imageQueue,this->videoSettings);
    }
    catch (const RError &rError)
    {
        RLogger::error("Failed to create animation file:  %s\n", rError.getMessage().toUtf8().constData());
        return;
    }
}

void ModelRecordsSelector::onRecordMarked(uint modelID, const QString &recordFileName)
{
    this->stopModalPhase();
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
    this->capturedFrames.clear();
    this->tree->setEnabled(true);
    this->playAction->setIcon(QIcon(":/icons/media/pixmaps/range-play_play.svg"));
    this->playAction->setText(tr("Play"));
    if (auto *main = qobject_cast<MainWindow *>(window())) main->progressAutoHideEnable();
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
            const auto &time = currentSession->getModel(modelID).getTimeSolver();
            this->capturedFrames[modelID].append(QJsonObject{
                {"sequence", int(this->capturedFrames.value(modelID).size()) + 1},
                {"recordNumber", int(time.getCurrentTimeStep()) + 1},
                {"timeSeconds", time.getComputedTime()},
                {"record", QFileInfo(this->loadedFrameFile).fileName()},
                {"image", QFileInfo(fileName).fileName()}});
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
    const bool modal = this->isModalResult();
    const bool staticField = this->isStaticDisplacementResult();
    this->phaseTimer->setInterval(staticField ? 50 : 20);
    const auto *session = Application::instance()->getSession();
    const auto selectedModels = session->getSelectedModelIDs();
    if (modal)
    {
        const auto &model = session->getModel(selectedModels.first());
        const auto &mode = model.getVariable(model.findVariable(R_VARIABLE_DISPLACEMENT));
        const double displayed = mode.getMaxValue() * mode.getVariableData().getScale();
        this->phaseFitAmplitudeM = 0.045 / model.findNodeScale();
        this->phaseFitGain = std::isfinite(displayed) && std::abs(displayed) > 0.0
            ? this->phaseFitAmplitudeM / displayed : 1.0;
    }
    this->updateModalPhase();
    this->playAction->setVisible(!modal && !staticField);
    this->recordAction->setVisible(!modal && !staticField);

    this->frameRecords.clear();
    if (selectedModels.size() == 1)
        this->frameRecords = this->tree->getRecordNumbers(selectedModels.first());

    const bool haveRecords = this->tree->getRecordCountInRange(uint(this->startSpin->value()),
                                                              uint(this->endSpin->value())) > 0;
    const bool canSeek = !this->markNextIndicator && !loading;
    this->playAction->setEnabled(this->markNextIndicator || (!loading && haveRecords));
    this->recordAction->setEnabled(canSeek && haveRecords);
    for (auto *action : this->seekActions) action->setEnabled(canSeek && haveRecords && !staticField);
    this->rangeControls->setEnabled(canSeek && haveRecords);
    this->playbackSpeed->setEnabled(!this->recordIndicator);

    const QSignalBlocker blocker(this->frameSlider);
    if (this->modeChoice)
    {
        const QSignalBlocker blockChoices(this->modeChoice);
        if (this->listedModes != this->frameRecords)
        {
            this->modeChoice->clear();
            for (const uint number : this->frameRecords)
                this->modeChoice->addItem(tr("Record %1").arg(number),number);
            this->listedModes = this->frameRecords;
        }
        const int index = this->modeChoice->findData(this->tree->getMarkedRecordNumber());
        this->modeChoice->setCurrentIndex(index < 0 && !this->frameRecords.isEmpty() ? 0 : index);
        this->modeChoice->setEnabled(canSeek && !this->frameRecords.isEmpty());
        this->animationSummary->setText(modal
            ? tr("Modal phase changes the displayed shape. Frequencies come from the loaded result.")
            : staticField ? tr("Static deformation cycles between zero and the committed scale multiplied by Amplitude. It displays one solved displacement field.")
            : tr("Playback follows the saved records. Physical time appears after a record loads."));
        if (modal)
        {
            const auto &mode = session->getModel(selectedModels.first()).getProblemSetup().getModalSetup();
            if (std::isfinite(mode.getFrequency()) && mode.getFrequency() > 0)
                this->animationSummary->setText(tr("Mode %1 · %2 Hz\nPhase playback uses the fitted display amplitude.")
                    .arg(mode.getMode() + 1)
                    .arg(QLocale().toString(mode.getFrequency(),'g',7)));
        }
    }
    this->frameSlider->setRange(0, qMax(0, int(this->frameRecords.size()) - 1));
    this->frameSlider->setEnabled(this->frameRecords.size() > 1 &&
                                  !this->markNextIndicator && !loading);
    if (staticField)
    {
        this->frameStatus->setText(tr("Single static displacement field · Display deformation cycle"));
        return;
    }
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
    this->frameStatus->setToolTip(tr("%1\n%2").arg(model.getName(), model.getFileName()));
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
    this->frameStatus->setText(model.getName() + " · " + status);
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
        if (auto *main = qobject_cast<MainWindow *>(window())) main->progressAutoHideDisable();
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
