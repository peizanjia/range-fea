#include <rbl_error.h>
#include <rbl_logger.h>

#include <QMediaRecorder>
#include <QMediaFormat>
#include <QVideoFrame>
#include <QVideoFrameInput>
#include <QUrl>
#include <QTimer>

#include "video_encoder.h"

VideoEncoder::VideoEncoder(const QString &fileName, const QQueue<QImage> &imageStack, const VideoSettings &videoSettings, QObject *parent)
    : QObject{parent}
    , videoSettings{videoSettings}
    , imageQueue{imageStack}
    , session{nullptr}
    , frameInput{nullptr}
    , encodedFrameCount{0}
    , inputEnded{false}
    , recordingFailed{false}
{
    this->session = new QMediaCaptureSession(this);

    QMediaRecorder *recorder = new QMediaRecorder(this);

    QMediaFormat mediaFormat = recorder->mediaFormat();
    mediaFormat.setFileFormat(this->videoSettings.getFileFormat());
    mediaFormat.setVideoCodec(this->videoSettings.getVideoCodec());

    recorder->setMediaFormat(mediaFormat);
    recorder->setQuality(QMediaRecorder::HighQuality);
    recorder->setVideoFrameRate(qreal(this->videoSettings.getFps()));
    recorder->setAutoStop(true);

    this->session->setRecorder(recorder);

    this->frameInput = new QVideoFrameInput(this);
    this->session->setVideoFrameInput(this->frameInput);

    QObject::connect(recorder,&QMediaRecorder::actualLocationChanged,this,&VideoEncoder::onActualLocationChanged);
    QObject::connect(recorder,&QMediaRecorder::errorOccurred,this,&VideoEncoder::onRecorderErrorOccurred);
    QObject::connect(recorder,&QMediaRecorder::recorderStateChanged,this,
        [this, recorder](QMediaRecorder::RecorderState state) {
            // stop()/end-of-stream finalization is asynchronous. Consumers may
            // open the file or delete this encoder as soon as finished is emitted.
            if (state == QMediaRecorder::StoppedState && this->inputEnded && !this->recordingFailed)
                emit this->finished(recorder->actualLocation().toLocalFile());
        });
    QObject::connect(this->frameInput,&QVideoFrameInput::readyToSendVideoFrame,this,&VideoEncoder::onReadyToSendVideoFrame);

    this->session->recorder()->setOutputLocation(QUrl::fromLocalFile(fileName));

    // Let the caller connect finished/failed before record() can report a
    // synchronous output-location error.
    QTimer::singleShot(0, this, [this]() {
        if (this->videoSettings.getFps() == 0 || this->imageQueue.isEmpty())
        {
            this->onRecorderErrorOccurred(QMediaRecorder::FormatError,
                tr("Video export requires frames and a positive frame rate."));
            return;
        }
        RLogger::info("Start recording\n");
        this->session->recorder()->record();
    });
}

void VideoEncoder::onActualLocationChanged(const QUrl &location)
{
    emit this->outputFileNameChanged(location.path());
}

void VideoEncoder::onReadyToSendVideoFrame()
{
    if (this->inputEnded || this->recordingFailed)
        return;
    uint encoded=0;

    const quint64 fps = this->videoSettings.getFps();
    while (!this->imageQueue.isEmpty())
    {
        QVideoFrame videoFrame(this->imageQueue.head());
        if (!videoFrame.isValid())
        {
            this->imageQueue.dequeue();
            RLogger::warning("Invalid video frame\n");
            continue;
        }
        videoFrame.setStreamFrameRate(qreal(fps));
        // Derive each boundary from the frame index to avoid accumulated
        // rounding at frame rates that do not divide a microsecond evenly.
        videoFrame.setStartTime(qint64(this->encodedFrameCount * 1000000 / fps));
        videoFrame.setEndTime(qint64((this->encodedFrameCount + 1) * 1000000 / fps));

        if (!this->frameInput->sendVideoFrame(videoFrame))
        {
            // Input not ready: keep the frame queued and retry on the next signal.
            break;
        }

        this->imageQueue.dequeue();
        this->encodedFrameCount++;
        encoded++;
    }
    RLogger::info("%llu (+%u) frames encoded\n",this->encodedFrameCount,encoded);

    if (this->imageQueue.isEmpty())
    {
        if (this->encodedFrameCount == 0)
        {
            this->onRecorderErrorOccurred(QMediaRecorder::FormatError, tr("No valid video frames were supplied."));
            this->session->recorder()->stop();
            return;
        }
        // Preserve backpressure for the end marker too. The recorder auto-stops
        // after accepting it and draining the queued frames.
        this->inputEnded = true;
        if (!this->frameInput->sendVideoFrame(QVideoFrame()))
            this->inputEnded = false;
    }
}

void VideoEncoder::onRecorderErrorOccurred(QMediaRecorder::Error, const QString &errorString)
{
    if (this->recordingFailed)
        return;
    this->recordingFailed = true;
    RLogger::error("Recorder error: %s\n",errorString.toUtf8().constData());
    emit this->failed();
}
