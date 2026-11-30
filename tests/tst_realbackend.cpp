#include <QtTest>
#include <QDataStream>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>

#include "audioextractionservice.h"
#include "configutils.h"
#include "playbackbackend.h"

class RealBackendTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir;
    QString wave;
private slots:
    void initTestCase()
    {
        QVERIFY(dir.isValid());
        qputenv("SDL_AUDIODRIVER", "dummy");
        wave = dir.filePath("source.wav");
        QFile file(wave);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QDataStream out(&file);
        out.setByteOrder(QDataStream::LittleEndian);
        const QByteArray pcm(3 * 16000, 0);
        out.writeRawData("RIFF", 4);
        out << quint32(pcm.size() + 36);
        out.writeRawData("WAVEfmt ", 8);
        out << quint32(16) << quint16(1) << quint16(1) << quint32(8000)
            << quint32(16000) << quint16(2) << quint16(16);
        out.writeRawData("data", 4);
        out << quint32(pcm.size());
        QCOMPARE(file.write(pcm), pcm.size());
    }

    void lifecycle()
    {
        QObject owner;
        const auto bundle = CreateDefaultPlaybackBackend(&owner);
        QVERIFY(bundle.backend);
        auto &player = *bundle.backend;
        QWidget target;
        const auto window = target.winId();
        QSignalSpy errors(bundle.events, &PlaybackEventSource::SigError);
        QSignalSpy stops(bundle.events, &PlaybackEventSource::SigUserStopFinished);
        QSignalSpy ends(bundle.events, &PlaybackEventSource::SigStopFinished);
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString url = QString("http://127.0.0.1:%1/media?regression-token=")
                            .arg(server.serverPort()) + QString(1800, 'a');
        player.start_play(url, window);
        QTRY_VERIFY(server.hasPendingConnections());
        player.OnPlaySeek(0.5);
        player.OnSeekForward();
        player.OnSeekBack();
        player.OnUserStop();
        QTRY_COMPARE(stops.count(), 1);
        server.nextPendingConnection()->abort();
        player.start_play(dir.filePath("missing.wav"), window);
        QTRY_COMPARE(errors.count(), 1);
        player.start_play(wave, window);
        player.start_play(wave, window);
        QTRY_COMPARE_WITH_TIMEOUT(ends.count(), 1, 10000);
        QCOMPARE(stops.count(), 1);
        QCOMPARE(errors.count(), 1);
        QFile log("PVideo-player.log");
        QVERIFY(log.open(QIODevice::ReadOnly));
        QVERIFY(!log.readAll().contains("regression-token"));
    }

    void videoPlayback()
    {
        const auto cli = QStandardPaths::findExecutable("ffmpeg");
        if (cli.isEmpty()) QSKIP("ffmpeg CLI is needed to generate the video fixture");
        const auto clip = dir.filePath("clip.mp4");
        QCOMPARE(QProcess::execute(cli, {"-v","error","-f","lavfi","-i","testsrc2=size=96x64:rate=10",
                                         "-t","1","-c:v","mpeg4",clip}), 0);
        QObject owner;
        const auto bundle = CreateDefaultPlaybackBackend(&owner);
        QVERIFY(bundle.backend);
        QWidget target;
        QSignalSpy ends(bundle.events, &PlaybackEventSource::SigStopFinished);
        QSignalSpy frames(bundle.events, &PlaybackEventSource::SigFrameDimensionsChanged);
        bundle.backend->start_play(clip, target.winId());
        QTRY_COMPARE_WITH_TIMEOUT(ends.count(), 1, 10000);
        QVERIFY(!frames.isEmpty());
        QCOMPARE(frames.first().at(0).toInt(), 96);
    }

    void atomicExport()
    {
        AudioExtractionService service;
        const QString destination = dir.filePath("export.wav");
        QVERIFY(service.extract(wave, destination));
        QFile output(destination);
        QVERIFY(output.open(QIODevice::ReadOnly));
        const auto previous = output.readAll();
        QVERIFY(previous.startsWith("RIFF"));
        QVERIFY(previous.size() >= 48000);
        output.close();

        const QString partial = dir.filePath("partial.wav");
        QVERIFY(QFile::copy(wave, partial));
        QVERIFY(QFile::resize(partial, 101));
        QVERIFY(!service.extract(partial, destination));
        QVERIFY(output.open(QIODevice::ReadOnly));
        QCOMPARE(output.readAll(), previous);
    }

    void multichannelAndStreamCopy()
    {
        const QString cli = QStandardPaths::findExecutable("ffmpeg");
        if (cli.isEmpty()) QSKIP("ffmpeg CLI is needed to generate the multichannel fixture");
        const QString planar = dir.filePath("planar.nut");
        QCOMPARE(QProcess::execute(cli, {"-v","error","-f","lavfi","-i",
                 "anullsrc=r=48000:cl=hexadecagonal","-t","0.25","-c:a","pcm_s16le_planar",planar}), 0);
        AudioExtractionService service;
        const auto wav = dir.filePath("multichannel.wav");
        QVERIFY(service.extract(planar, wav));
        QFile file(wav);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QCOMPARE(bytes.mid(22, 2), QByteArray::fromHex("1000"));
        QVERIFY(bytes.size() >= 12000 * 16 * 2);

        const auto encoded = dir.filePath("encoded.m4a");
        const auto copy = dir.filePath("copied.m4a");
        QVERIFY(service.extract(wave, encoded));
        QVERIFY(service.extract(encoded, copy));
        QCOMPARE(QProcess::execute(cli, {"-v","error","-xerror","-i",copy,"-f","null","-"}), 0);
    }

    void privateLocators()
    {
        QStandardPaths::setTestModeEnabled(true);
        const auto previousName = qApp->applicationName();
        qApp->setApplicationName(QUuid::createUuid().toString(QUuid::WithoutBraces));
        const auto path = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
        const auto cleanup = qScopeGuard([&] {
            QFile::remove(path + "/player_config.ini");
            QDir().rmdir(path);
            qApp->setApplicationName(previousName);
            QStandardPaths::setTestModeEnabled(false);
        });
        const QString secret("rtsp://name:private-token@localhost/live");
        const QString signedUrl("https://localhost/live?key=private-token");
        const QString safe("https://localhost/media");
        QStringList playlist{safe, secret, signedUrl};
        QSettings legacy(path + "/player_config.ini", QSettings::IniFormat);
        legacy.setValue("playlist/files", playlist);
        legacy.setValue("playback_pos/old/path", signedUrl);
        legacy.beginWriteArray("play_history/items", 1);
        legacy.setArrayIndex(0);
        legacy.setValue("path", secret);
        legacy.endArray();
        legacy.sync();
        QStringList restored;
        ConfigUtils::LoadPlaylist(restored);
        QCOMPARE(restored, QStringList{safe});
        ConfigUtils::SavePlaylist(playlist);
        ConfigUtils::SavePlaybackPos(secret, 10);
        ConfigUtils::SavePlayHistory({{signedUrl, 10, 100, {}}});
        QFile ini(legacy.fileName());
        QVERIFY(ini.open(QIODevice::ReadOnly));
        QVERIFY(!ini.readAll().contains("private-token"));
    }
};

QTEST_MAIN(RealBackendTest)
#include "tst_realbackend.moc"
