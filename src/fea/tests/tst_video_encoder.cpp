#include "video_encoder.h"

#include <QMediaPlayer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVideoSink>
#include <QVideoFrame>
#include <QFile>

class TestVideoEncoder : public QObject
{
    Q_OBJECT

private slots:
    void reportsFailure_data()
    {
        QTest::addColumn<QString>("failure");
        QTest::newRow("output-location") << QString("output");
        QTest::newRow("zero-fps") << QString("fps");
        QTest::newRow("empty-input") << QString("empty");
        QTest::newRow("invalid-frame") << QString("invalid");
    }

    void reportsFailure()
    {
        QFETCH(QString, failure);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QQueue<QImage> frames;
        if (failure != "empty")
        {
            QImage image;
            if (failure != "invalid")
            {
                image = QImage(320, 240, QImage::Format_RGB32);
                image.fill(Qt::red);
            }
            frames.enqueue(image);
        }
        VideoSettings settings;
        if (failure == "fps") settings.setFps(0);
        QString path = directory.filePath("result.mp4");
        if (failure == "output")
        {
            QFile blocker(directory.filePath("not-directory"));
            QVERIFY(blocker.open(QIODevice::WriteOnly));
            blocker.close();
            path = blocker.fileName() + "/result.mp4";
        }
        VideoEncoder encoder(path, frames, settings);
        QSignalSpy finished(&encoder, &VideoEncoder::finished);
        QSignalSpy failed(&encoder, &VideoEncoder::failed);
        QVERIFY(failed.wait(20000));
        QCOMPARE(failed.count(), 1);
        QCOMPARE(finished.count(), 0);
    }

    void finalizesBeforeFinished_data()
    {
        QTest::addColumn<int>("frameCount");
        QTest::addColumn<int>("fps");
        QTest::addColumn<int>("videoCodec");
        const int h264 = int(QMediaFormat::VideoCodec::H264);
        QTest::newRow("single-frame") << 1 << 24 << h264;
        QTest::newRow("thirty-frames") << 30 << 24 << h264;
        QTest::newRow("sixty-fps") << 60 << 60 << h264;
        QTest::newRow("fixed-cadence-mp4") << 30 << 24 << int(QMediaFormat::VideoCodec::MPEG4);
    }

    void finalizesBeforeFinished()
    {
        QFETCH(int, frameCount);
        QFETCH(int, fps);
        QFETCH(int, videoCodec);
        const auto codec = QMediaFormat::VideoCodec(videoCodec);
        QMediaFormat format(QMediaFormat::MPEG4);
        format.setVideoCodec(codec);
        if (!format.isSupported(QMediaFormat::Encode) || !format.isSupported(QMediaFormat::Decode))
            QSKIP("This Qt media backend cannot encode and decode this codec in MP4.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QQueue<QImage> frames;
        for (int i = 0; i < frameCount; ++i)
        {
            QImage frame(320, 240, QImage::Format_RGB32);
            frame.fill(QColor::fromHsv(i * 11 % 360, 255, 255));
            frames.enqueue(frame);
        }
        VideoSettings settings;
        settings.setFps(uint(fps));
        settings.setVideoCodec(codec);
        auto *encoder = new VideoEncoder(directory.filePath("result.mp4"), frames, settings);
        QSignalSpy finished(encoder, &VideoEncoder::finished);
        QSignalSpy failed(encoder, &VideoEncoder::failed);
        auto *recorder = encoder->findChild<QMediaRecorder *>();
        QVERIFY(recorder);
        bool finalizedAtSignal = false;
        connect(encoder, &VideoEncoder::finished, this, [&]() {
            finalizedAtSignal = recorder->recorderState() == QMediaRecorder::StoppedState;
        });
        QVERIFY(finished.wait(20000));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(failed.count(), 0);
        QVERIFY(finalizedAtSignal);
        const QString outputPath = finished.first().first().toString();
        // A real consumer can destroy the encoder and open the output at once.
        delete encoder;

        QMediaPlayer player;
        QVideoSink sink;
        player.setVideoSink(&sink);
        int decodedFrames = 0;
        connect(&sink, &QVideoSink::videoFrameChanged, this, [&](const QVideoFrame &frame) {
            if (frame.isValid()) ++decodedFrames;
        });
        player.setSource(QUrl::fromLocalFile(outputPath));
        player.play();
        QTRY_COMPARE_WITH_TIMEOUT(player.mediaStatus(), QMediaPlayer::EndOfMedia, 20000);
        QCOMPARE(player.error(), QMediaPlayer::NoError);
        QCOMPARE(decodedFrames, frameCount);
        if (codec == QMediaFormat::VideoCodec::MPEG4)
            QVERIFY(qAbs(player.duration() - frameCount * 1000.0 / fps) <= 1000.0 / fps);
        qInfo() << "Decoded" << decodedFrames << "frames; duration ms" << player.duration()
                << "expected ms" << frameCount * 1000.0 / fps;
    }
};

QTEST_MAIN(TestVideoEncoder)
#include "tst_video_encoder.moc"
