#include "headless.h"
#include <QtTest>
#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDate>
#include <QImage>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScreen>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QWindow>
#include "backend.h"
#include "regionselector.h"
#include "appsettings.h"
#include "videorecorder.h"
#include "mp4duration.h"
#ifdef Q_OS_MACOS
#include <CoreGraphics/CoreGraphics.h>
#endif

class RecordingTests : public QObject {
    Q_OBJECT
private slots:
    void recordingArguments();
    void configuredRecordingRootAndFailureAreIsolated();
    void indicatorPlacement();
    void videoSelectorIsSingleRegion();
    void desktopRecording();
    void trimKeepsOriginalOnDismissAndInvalidRange();
    void trimHeadAndTailWithStreamCopy();
    void trimReorderedFrames_data();
    void trimReorderedFrames();
    void mp4DurationBounds_data();
    void mp4DurationBounds();
    void trimCopyProgressAndReset();
    void trimCopiesAudioAndVideo();
    void trimThumbnailsFollowWindow();
    void trimShortClipsAtEof();
    void trimCancellationPreservesOriginal();
    void trimReplacementFailurePreservesOriginal();
    void trimThumbnailsResumeAfterCancelAndFailure();
#ifdef Q_OS_MACOS
    void cancellationTimeoutDiscards();
    void interactiveCancellationTimeout();
#endif
};

static AppSettings &isolatedRecordingSettings() {
    static QTemporaryDir *directory = new QTemporaryDir;
    static AppSettings *settings = [] {
        AppSettings::Paths paths;
        paths.settingsFile = directory->filePath("config/settings.ini");
        paths.guideFile = directory->filePath("config/settings-format.md");
        paths.defaultPicturesRoot = directory->filePath("Pictures/snitt");
        paths.defaultVideosRoot = directory->filePath("Videos/snitt");
        return new AppSettings(paths);
    }();
    Q_ASSERT(directory->isValid());
    return *settings;
}

static QString makeFourColorClip(const QString &directory) {
    const QString path = QDir(directory).filePath("source.mp4");
    const QString ffmpeg = recording::toolPath("ffmpeg");
    if (ffmpeg.isEmpty()) return {};
    QProcess process;
    QStringList args {"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
        "color=c=black:s=160x90:r=30:d=4", "-vf",
        "drawbox=c=red:t=fill:enable='lt(t,1)',"
        "drawbox=c=green:t=fill:enable='gte(t,1)*lt(t,2)',"
        "drawbox=c=blue:t=fill:enable='gte(t,2)*lt(t,3)',"
        "drawbox=c=yellow:t=fill:enable='gte(t,3)'",
        "-c:v", "libx264", "-g", "30", "-pix_fmt", "yuv420p", "-movflags", "+faststart", path};
    process.start(ffmpeg, args);
    if (!process.waitForFinished(15000) || process.exitCode() != 0) return {};
    return path;
}

static QByteArray clipPixels(const QString &path) {
    QProcess decoder;
    decoder.start(recording::toolPath("ffmpeg"), {"-hide_banner", "-loglevel", "error",
        "-i", path, "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"});
    if (!decoder.waitForFinished(15000) || decoder.exitCode() != 0) return {};
    return decoder.readAllStandardOutput();
}

void RecordingTests::trimKeepsOriginalOnDismissAndInvalidRange() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY2(!path.isEmpty(), "Could not make the four-color recording fixture");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
    file.close();
    TrimSession trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    QVERIFY(trim.duration() > 3000);
    trim.exportRange(-1, 2000);
    QVERIFY(!trim.problem().isEmpty());
    QVERIFY(!trim.busy());
    trim.keepOriginal();
    QCOMPARE(finalized.size(), 1);
    QCOMPARE(finalized.first().first().toString(), path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256), original);
    file.close();
    QVERIFY(QDir(directory.path()).entryList({".snitt-trim-*.mp4"}, QDir::Files).isEmpty());
    finalized.clear();
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    trim.exportRange(0, trim.duration());
    QCOMPARE(finalized.size(), 1);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256), original);
    file.close();
}

static QStringList packetHashes(const QString &path, const QString &stream = "v:0") {
    QProcess probe;
    probe.start(recording::toolPath("ffprobe"), {"-v", "error", "-show_packets",
        "-show_data_hash", "sha256", "-select_streams", stream,
        "-show_entries", "packet=data_hash", "-of", "json", path});
    if (!probe.waitForFinished(15000) || probe.exitCode() != 0) return {};
    QStringList hashes;
    const auto packets = QJsonDocument::fromJson(probe.readAllStandardOutput()).object().value("packets").toArray();
    for (const auto &packet : packets) hashes.append(packet.toObject().value("data_hash").toString());
    return hashes;
}

void RecordingTests::trimHeadAndTailWithStreamCopy() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY2(!path.isEmpty(), "Could not make the four-color recording fixture");
    const QStringList originalPackets = packetHashes(path);
    QVERIFY(!originalPackets.isEmpty());
    TrimSession trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    QVERIFY(trim.duration() > 3000);
    trim.exportRange(1100, 2100);
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy() || !trim.problem().isEmpty(), 60000);
    QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));
    QCOMPARE(finalized.size(), 1);
    QCOMPARE(finalized.first().first().toString(), path);
    const QStringList copiedPackets = packetHashes(path);
    QVERIFY(!copiedPackets.isEmpty());
    QVERIFY(copiedPackets.size() < originalPackets.size());
    const int firstPacket = originalPackets.indexOf(copiedPackets.first());
    QVERIFY(firstPacket >= 0);
    QCOMPARE(copiedPackets, originalPackets.mid(firstPacket, copiedPackets.size()));
    const QByteArray decoded = clipPixels(path);
    const qsizetype frameSize = 160 * 90 * 3;
    QVERIFY(decoded.size() >= frameSize * 25);
    // Stream copy retains reorder frames at the tail (up to four at 30 fps).
    QVERIFY(decoded.size() <= frameSize * 34);
    const auto pixel = [&](qsizetype offset) {
        const qsizetype middle = offset + (45 * 160 + 80) * 3;
        return QColor(uchar(decoded[middle]), uchar(decoded[middle + 1]), uchar(decoded[middle + 2]));
    };
    const QColor first = pixel(0);
    const QColor last = pixel(decoded.size() - frameSize);
    QVERIFY2(first.green() > first.red() * 1.5 && first.green() > first.blue() * 1.5,
             qPrintable(QStringLiteral("First frame %1 was not green").arg(first.name())));
    QVERIFY2(last.blue() > last.red() * 1.5 && last.blue() > last.green() * 1.5,
             qPrintable(QStringLiteral("Last frame %1 was not blue").arg(last.name())));
    QVERIFY(QDir(directory.path()).entryList({".snitt-trim-*.mp4"}, QDir::Files).isEmpty());
}

void RecordingTests::trimCopiesAudioAndVideo() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("audio-video.mp4");
    QProcess fixture;
    fixture.start(recording::toolPath("ffmpeg"), {"-v", "error", "-y", "-f", "lavfi",
        "-i", "testsrc2=size=160x90:rate=30:duration=4", "-f", "lavfi",
        "-i", "sine=frequency=440:duration=4", "-c:v", "libx264", "-g", "120",
        "-c:a", "aac", path});
    QVERIFY(fixture.waitForFinished(15000));
    QCOMPARE(fixture.exitCode(), 0);
    // Cut between keyframes, trim that result again, then keep a short EOF tail.
    qint64 duration = 4000;
    for (const auto range : {QPair<qint64, qint64>(1200, 3750), {300, 1300}, {800, 1000}}) {
        const auto video = packetHashes(path, "v:0");
        const auto audio = packetHashes(path, "a:0");
        QVERIFY(!video.isEmpty());
        QVERIFY(!audio.isEmpty());
        TrimSession trim;
        QSignalSpy finalized(&trim, &TrimSession::finalized);
        trim.open(path);
        trim.setDuration(duration);
        trim.exportRange(range.first, range.second);
        QTRY_VERIFY_WITH_TIMEOUT(!trim.busy(), 15000);
        QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));
        QCOMPARE(finalized.size(), 1);
        for (const auto stream : {QString("v:0"), QString("a:0")}) {
            const auto original = stream == "v:0" ? video : audio;
            const auto copied = packetHashes(path, stream);
            QVERIFY(!copied.isEmpty());
            const int first = original.indexOf(copied.first());
            QVERIFY(first >= 0);
            QCOMPARE(copied, original.mid(first, copied.size()));
        }
        QVERIFY(!clipPixels(path).isEmpty());
        duration = range.second - range.first;
    }
}

void RecordingTests::trimReorderedFrames_data() {
    QTest::addColumn<QString>("selection");
    QTest::addColumn<qint64>("endMs");
    QTest::addColumn<bool>("audio");
    // Sparse initial frames produce a large decode/presentation offset, as in
    // ScreenCaptureKit recordings. A plain -t stream copy keeps a visible tail.
    QTest::newRow("large-reorder-delay") << QString("eq(n,0)+eq(n,12)+gte(n,24)") << qint64(7070) << false;
    QTest::newRow("large-reorder-delay-audio") << QString("eq(n,0)+eq(n,12)+gte(n,24)") << qint64(7070) << true;
    QTest::newRow("end-in-held-frame") << QString("lt(t,1)+gte(t,2)") << qint64(1500) << false;
}

void RecordingTests::trimReorderedFrames() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the fixture");
    QFETCH(QString, selection);
    QFETCH(qint64, endMs);
    QFETCH(bool, audio);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("sparse.mp4");
    QProcess fixture;
    QStringList args {"-v", "error", "-y", "-f", "lavfi", "-i", "color=c=red:s=160x90:r=30:d=10"};
    if (audio) args << "-f" << "lavfi" << "-i" << "sine=frequency=440:duration=10";
    args << "-vf" << QString("drawbox=c=green:t=fill:enable='gte(t,4)*lt(t,7.1)',"
                            "drawbox=c=blue:t=fill:enable='gte(t,7.1)',select='%1'").arg(selection)
         << "-fps_mode" << "vfr" << "-c:v" << "libx264" << "-g" << "300" << "-bf" << "3";
    if (audio) args << "-c:a" << "aac";
    args << path;
    fixture.start(recording::toolPath("ffmpeg"), args);
    QVERIFY(fixture.waitForFinished(15000));
    QVERIFY2(fixture.exitCode() == 0, fixture.readAllStandardError().constData());
    const auto videoPackets = packetHashes(path);
    const auto audioPackets = audio ? packetHashes(path, "a:0") : QStringList();

    TrimSession trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    trim.setDuration(10000);
    trim.exportRange(960, endMs);
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy(), 15000);
    QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));
    QCOMPARE(finalized.size(), 1);
    const auto copied = packetHashes(path);
    QVERIFY(!copied.isEmpty());
    const int first = videoPackets.indexOf(copied.first());
    QVERIFY(first >= 0);
    QCOMPARE(copied, videoPackets.mid(first, copied.size()));
    if (audio) {
        const auto copiedAudio = packetHashes(path, "a:0");
        QVERIFY(!copiedAudio.isEmpty());
        const int firstAudio = audioPackets.indexOf(copiedAudio.first());
        QVERIFY(firstAudio >= 0);
        QCOMPARE(copiedAudio, audioPackets.mid(firstAudio, copiedAudio.size()));
    }
    QProcess probe;
    probe.start(recording::toolPath("ffprobe"), {"-v", "error", "-show_format", "-show_streams", "-of", "json", path});
    QVERIFY(probe.waitForFinished(15000));
    QCOMPARE(probe.exitCode(), 0);
    const auto info = QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    QCOMPARE(qRound64(info.value("format").toObject().value("duration").toString().toDouble() * 1000), endMs - 960);
    for (const auto &stream : info.value("streams").toArray())
        QVERIFY(stream.toObject().value("duration").toString().toDouble() * 1000 <= endMs - 960 + 2);
    const QByteArray pixels = clipPixels(path);
    const qsizetype frameSize = 160 * 90 * 3;
    QVERIFY(pixels.size() >= frameSize);
    // Decode without an output -t: the MP4 edit list itself must suppress blue
    // frames beyond 7.07s, while retaining the green content inside the range.
    bool sawGreen = false;
    for (qsizetype frame = 0; frame + frameSize <= pixels.size(); frame += frameSize) {
        const qsizetype middle = frame + (45 * 160 + 80) * 3;
        const int r = uchar(pixels[middle]), g = uchar(pixels[middle + 1]), b = uchar(pixels[middle + 2]);
        QVERIFY2(b < qMax(r, g), "A frame beyond the chosen end was presented");
        sawGreen |= g > r * 2;
    }
    QCOMPARE(sawGreen, endMs > 4000);
    QVERIFY(QDir(directory.path()).entryList({".snitt-trim-*.mp4"}, QDir::Files | QDir::Hidden).isEmpty());
}

void RecordingTests::mp4DurationBounds_data() {
    QTest::addColumn<bool>("wide");
    QTest::newRow("32-bit") << false;
    QTest::newRow("64-bit") << true;
}

void RecordingTests::mp4DurationBounds() {
    QFETCH(bool, wide);
    const auto number = [](quint64 value, int bytes) {
        QByteArray data(bytes, '\0');
        for (int i = bytes - 1; i >= 0; --i) { data[i] = char(value & 0xff); value >>= 8; }
        return data;
    };
    const auto box = [&](const char *type, const QByteArray &data) {
        return (wide ? number(1, 4) + QByteArray(type) + number(data.size() + 16, 8)
                     : number(data.size() + 8, 4) + QByteArray(type)) + data;
    };
    const int bytes = wide ? 8 : 4;
    const auto header = [&](bool track, quint64 duration) {
        QByteArray data(track ? (wide ? 96 : 84) : (wide ? 112 : 100), '\0');
        data[0] = wide ? 1 : 0;
        const int offset = wide ? 24 : 16;
        if (!track) data.replace(offset - 4, 4, number(2000, 4));
        data.replace(offset + (track ? 4 : 0), bytes, number(duration, bytes));
        return data;
    };
    const auto movie = [&](quint64 duration, bool badRate = false) {
        QByteArray edits = number(wide ? 0x01000000 : 0, 4) + number(2, 4);
        // A delayed track has an empty edit followed by one media edit. Keep
        // its delay/media time; change only the presentation duration.
        edits += number(20, bytes) + QByteArray(bytes, '\xff') + number(0x10000, 4);
        edits += number(duration - 20, bytes) + number(800, bytes) + number(badRate ? 0x20000 : 0x10000, 4);
        const QByteArray track = box("tkhd", header(true, duration)) + box("edts", box("elst", edits))
            + box("mdia", box("mdhd", QByteArray("encoded sample timing unchanged")));
        return box("ftyp", QByteArray("isom")) + box("moov", box("mvhd", header(false, duration)) + box("trak", track))
            + box("mdat", QByteArray("encoded video unchanged"));
    };
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("metadata.mp4");
    const auto write = [&](const QByteArray &data) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    };
    const auto read = [&] {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    QVERIFY(write(movie(20000)));
    QVERIFY(limitMp4Duration(path, 3055));
    QCOMPARE(read(), movie(6110));
    // Never inflate duration to make a truncated export appear complete.
    QVERIFY(limitMp4Duration(path, 9000));
    QCOMPARE(read(), movie(6110));
    for (const QByteArray &invalid : {movie(20000, true), movie(20000).chopped(1), QByteArray("broken")}) {
        QVERIFY(write(invalid));
        QVERIFY(!limitMp4Duration(path, 3055));
        QCOMPARE(read(), invalid);
    }
}

void RecordingTests::trimThumbnailsFollowWindow() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the color fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY(!path.isEmpty());
    QFile source(path);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256);
    source.close();
    TrimSession trim;
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    const auto thumbnailsReady = [&] {
        if (trim.thumbnails().size() != 12) return false;
        for (const QString &url : trim.thumbnails()) if (url.isEmpty()) return false;
        return true;
    };
    const auto colorAt = [&](int index) {
        const QImage image(QUrl(trim.thumbnails().at(index)).toLocalFile());
        return image.isNull() ? QColor() : image.pixelColor(image.width() / 2, image.height() / 2);
    };
    const auto isRed = [](QColor c) { return c.red() > 90 && c.red() > c.green() * 2 && c.red() > c.blue() * 2; };
    const auto isGreen = [](QColor c) { return c.green() > 60 && c.green() > c.red() * 2 && c.green() > c.blue() * 2; };
    const auto isBlue = [](QColor c) { return c.blue() > 90 && c.blue() > c.red() * 2 && c.blue() > c.green() * 2; };
    const auto isYellow = [](QColor c) { return c.red() > 90 && c.green() > 90 && c.blue() < 60; };
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailsReady(), 45000);
    QVERIFY2(isRed(colorAt(0)), qPrintable(colorAt(0).name()));
    QVERIFY2(isYellow(colorAt(11)), qPrintable(colorAt(11).name()));

    // The last displayed frame spans the interval from its final PTS to the
    // container duration. A narrow EOF zoom must fill every slot with yellow.
    trim.setThumbnailWindow(3900, 4000);
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailsReady(), 45000);
    for (int index = 0; index < 12; ++index)
        QVERIFY2(isYellow(colorAt(index)), qPrintable(QStringLiteral("EOF slot %1: %2")
            .arg(index).arg(colorAt(index).name())));
    QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));

    // A reachable selection zoom ends before the container, but its final
    // sample at 3.976 seconds is still displayed by the last yellow frame.
    trim.setThumbnailWindow(3856, 3981);
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailsReady(), 45000);
    for (int index = 0; index < 12; ++index)
        QVERIFY2(isYellow(colorAt(index)), qPrintable(QStringLiteral("Interior EOF slot %1: %2")
            .arg(index).arg(colorAt(index).name())));
    QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));

    trim.setThumbnailWindow(1375, 2625);
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailsReady(), 45000);
    QVERIFY2(isGreen(colorAt(0)), qPrintable(colorAt(0).name()));
    QVERIFY2(isBlue(colorAt(11)), qPrintable(colorAt(11).name()));

    // Switch twice before older asynchronous results finish; only the latest
    // full-width strip may be published.
    trim.setThumbnailWindow(1625, 2375);
    trim.setThumbnailWindow(0, 4000);
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailsReady(), 45000);
    QTest::qWait(500);
    QVERIFY2(isRed(colorAt(0)), qPrintable(colorAt(0).name()));
    QVERIFY2(isYellow(colorAt(11)), qPrintable(colorAt(11).name()));
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
}

void RecordingTests::trimShortClipsAtEof() {
    const QString ffmpeg = recording::toolPath("ffmpeg");
    if (ffmpeg.isEmpty()) QSKIP("FFmpeg is needed for the short video fixtures");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    for (const auto &fixture : {qMakePair(QStringLiteral("one-frame"), QStringLiteral("10")),
                               qMakePair(QStringLiteral("three-frames"), QStringLiteral("30000/1001"))}) {
        const QString path = directory.filePath(fixture.first + ".mp4");
        QProcess encoder;
        QStringList args {"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
            "-i", QStringLiteral("color=c=blue:s=160x90:r=%1:d=0.1").arg(fixture.second),
        };
        if (fixture.first == "three-frames")
            args << "-vf" << "drawbox=c=red:t=fill:enable='lt(t,0.06)'";
        args << "-c:v" << "libx264" << "-pix_fmt" << "yuv420p" << path;
        encoder.start(ffmpeg, args);
        QVERIFY(encoder.waitForFinished(15000));
        QCOMPARE(encoder.exitCode(), 0);
        TrimSession trim;
        trim.open(path);
        if (trim.duration() == 0) trim.setDuration(100);
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            if (trim.thumbnails().size() != 12) return false;
            for (int index = 0; index < 12; ++index) {
                const QString url = trim.thumbnails().at(index);
                if (url.isEmpty()) return false;
                const QImage image(QUrl(url).toLocalFile());
                if (image.isNull()) return false;
                const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
                const bool expectBlue = fixture.first == "one-frame" || index >= 8;
                if (expectBlue && (center.blue() < 90 || center.blue() < center.red() * 2
                    || center.blue() < center.green() * 2)) return false;
                if (fixture.first == "three-frames" && index == 0
                    && (center.red() < 90 || center.red() < center.blue() * 2)) return false;
            }
            return true;
        })(), 15000);
        QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));
    }

    // MP4 preserves the six-second display duration of this one packet. The
    // last 100 ms is many retry windows away from its only PTS at zero.
    const QString heldPath = directory.filePath("held-six.mp4");
    QProcess heldEncoder;
    heldEncoder.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
        "-i", "color=c=blue:s=160x90:r=1/6:d=6", "-frames:v", "1", "-c:v", "libx264",
        "-pix_fmt", "yuv420p", heldPath});
    QVERIFY(heldEncoder.waitForFinished(15000));
    QCOMPARE(heldEncoder.exitCode(), 0);
    TrimSession held;
    held.open(heldPath);
    if (held.duration() == 0) held.setDuration(6000);
    QVERIFY(held.duration() >= 5900);
    held.setThumbnailWindow(held.duration() - 100, held.duration());
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        if (held.thumbnails().size() != 12) return false;
        for (const QString &url : held.thumbnails()) {
            if (url.isEmpty()) return false;
            const QImage image(QUrl(url).toLocalFile());
            if (image.isNull()) return false;
            const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
            if (center.blue() < 90 || center.blue() < center.red() * 2
                || center.blue() < center.green() * 2) return false;
        }
        return true;
    })(), 15000);
    QVERIFY2(held.problem().isEmpty(), qPrintable(held.problem()));

    const QString firstGeneration = held.thumbnails().constFirst();
    // Every point in this interior zoom lies in the sole frame's six-second
    // display interval, far beyond its PTS at zero.
    held.setThumbnailWindow(held.duration() - 200, held.duration() - 100);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        if (held.thumbnails().size() != 12 || held.thumbnails().constFirst() == firstGeneration)
            return false;
        for (const QString &url : held.thumbnails()) {
            if (url.isEmpty()) return false;
            const QImage image(QUrl(url).toLocalFile());
            if (image.isNull()) return false;
            const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
            if (center.blue() < 90 || center.blue() < center.red() * 2
                || center.blue() < center.green() * 2) return false;
        }
        return true;
    })(), 15000);
    QVERIFY2(held.problem().isEmpty(), qPrintable(held.problem()));
    const QString secondGeneration = held.thumbnails().constFirst();
    held.keepOriginal();
    held.open(heldPath);
    if (held.duration() == 0) held.setDuration(6000);
    held.setThumbnailWindow(held.duration() - 200, held.duration() - 100);
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        if (held.thumbnails().size() != 12 || held.thumbnails().constFirst() == secondGeneration)
            return false;
        for (const QString &url : held.thumbnails()) {
            if (url.isEmpty()) return false;
            const QImage image(QUrl(url).toLocalFile());
            if (image.isNull()) return false;
            const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
            if (center.blue() < 90 || center.blue() < center.red() * 2
                || center.blue() < center.green() * 2) return false;
        }
        return true;
    })(), 15000);
    QVERIFY2(held.problem().isEmpty(), qPrintable(held.problem()));

    // A real variable-frame-rate MP4 with PTS gaps of 0.2 and 1.1 seconds.
    // The blue final sample is held until the container's 1.34-second end.
    for (const auto &color : {QStringLiteral("red"), QStringLiteral("green"), QStringLiteral("blue")}) {
        QImage image(160, 90, QImage::Format_RGB32);
        image.fill(QColor(color));
        QVERIFY(image.save(directory.filePath(color + ".png")));
    }
    QFile list(directory.filePath("vfr.ffconcat"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write("ffconcat version 1.0\nfile red.png\nduration 0.2\n"
               "file green.png\nduration 1.1\nfile blue.png\nduration 0.04\n");
    list.close();
    const QString vfrPath = directory.filePath("vfr.mp4");
    QProcess vfrEncoder;
    vfrEncoder.setWorkingDirectory(directory.path());
    vfrEncoder.start(ffmpeg, {"-hide_banner", "-loglevel", "error", "-y", "-f", "concat",
        "-safe", "0", "-i", list.fileName(), "-fps_mode", "vfr", "-c:v", "libx264",
        "-pix_fmt", "yuv420p", vfrPath});
    QVERIFY(vfrEncoder.waitForFinished(15000));
    QCOMPARE(vfrEncoder.exitCode(), 0);
    TrimSession vfr;
    vfr.open(vfrPath);
    if (vfr.duration() == 0) vfr.setDuration(1340);
    QVERIFY(vfr.duration() >= 1320);
    vfr.setThumbnailWindow(vfr.duration() - 20, vfr.duration());
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        if (vfr.thumbnails().size() != 12) return false;
        for (const QString &url : vfr.thumbnails()) {
            if (url.isEmpty()) return false;
            const QImage image(QUrl(url).toLocalFile());
            if (image.isNull()) return false;
            const QColor center = image.pixelColor(image.width() / 2, image.height() / 2);
            if (center.blue() < 90 || center.blue() < center.red() * 2
                || center.blue() < center.green() * 2) return false;
        }
        return true;
    })(), 15000);
    QVERIFY2(vfr.problem().isEmpty(), qPrintable(vfr.problem()));
}

void RecordingTests::trimCancellationPreservesOriginal() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY(!path.isEmpty());
    QFile source(path);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256);
    source.close();
    TrimSession trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    trim.exportRange(500, 2500);
    QVERIFY(trim.busy());
    trim.cancelExport();
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy(), 15000);
    QVERIFY(finalized.isEmpty());
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
    source.close();
    QVERIFY(QDir(directory.path()).entryList({".snitt-trim-*.mp4"}, QDir::Files).isEmpty());
    trim.keepOriginal();
    QCOMPARE(finalized.size(), 1);
}

void RecordingTests::trimReplacementFailurePreservesOriginal() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    class FailingReplacement : public TrimSession {
    protected:
        bool replaceFile(const QString &, const QString &, QString *problem) override {
            *problem = QStringLiteral("Simulated replacement failure; original preserved.");
            return false;
        }
    };
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY(!path.isEmpty());
    QFile source(path);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256);
    source.close();
    FailingReplacement trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    if (trim.duration() == 0) trim.setDuration(4000);
    trim.exportRange(1100, 2100);
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy() || !trim.problem().isEmpty(), 60000);
    QVERIFY(!trim.problem().isEmpty());
    QCOMPARE(trim.progress(), 0.0);
    QVERIFY(finalized.isEmpty());
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
    source.close();
    QVERIFY(QDir(directory.path()).entryList({".snitt-trim-*.mp4"}, QDir::Files).isEmpty());
}

void RecordingTests::trimThumbnailsResumeAfterCancelAndFailure() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = makeFourColorClip(directory.path());
    QVERIFY(!path.isEmpty());
    QFile source(path);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256);
    source.close();
    const auto allReady = [](const TrimSession &trim) {
        if (trim.thumbnails().size() != 12) return false;
        for (const QString &url : trim.thumbnails()) if (url.isEmpty()) return false;
        return true;
    };
    const auto noTemporaryOutput = [&] {
        return QDir(directory.path()).entryList({".snitt-trim-*.mp4", ".snitt-original-*.mp4"}, QDir::Files).isEmpty();
    };
    {
        TrimSession trim;
        trim.open(path);
        trim.setDuration(4000);
        QVERIFY(!allReady(trim)); // Export starts before the sequential filmstrip finishes.
        trim.exportRange(500, 2500);
        QVERIFY(trim.busy());
        trim.cancelExport();
        QTRY_VERIFY_WITH_TIMEOUT(!trim.busy(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(allReady(trim), 45000);
        QCOMPARE(trim.path(), path);
        QVERIFY(noTemporaryOutput());
        QVERIFY(source.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
        source.close();
    }
    class FailOnce : public TrimSession {
    public:
        bool failNext = true;
    protected:
        bool replaceFile(const QString &temporary, const QString &originalPath, QString *problem) override {
            if (failNext) {
                failNext = false;
                *problem = QStringLiteral("Simulated replacement failure; original preserved.");
                return false;
            }
            return TrimSession::replaceFile(temporary, originalPath, problem);
        }
    } trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    trim.setDuration(4000);
    QVERIFY(!allReady(trim));
    trim.exportRange(1100, 2100);
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy() || !trim.problem().isEmpty(), 60000);
    QVERIFY(!trim.problem().isEmpty());
    QVERIFY(finalized.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(allReady(trim), 45000);
    QVERIFY(noTemporaryOutput());
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
    source.close();
    trim.exportRange(1100, 2100);
    QTRY_VERIFY_WITH_TIMEOUT(finalized.size() == 1 || !trim.problem().isEmpty(), 60000);
    QCOMPARE(finalized.size(), 1);
    QCOMPARE(finalized.first().first().toString(), path);
    QVERIFY(trim.path().isEmpty());
    QVERIFY(noTemporaryOutput());
    QTemporaryDir nextDirectory;
    QVERIFY(nextDirectory.isValid());
    const QString nextPath = makeFourColorClip(nextDirectory.path());
    QVERIFY(!nextPath.isEmpty());
    trim.open(nextPath);
    trim.setDuration(4000);
    QTRY_VERIFY_WITH_TIMEOUT(allReady(trim), 45000);
    const QString thumbnailDirectory = QFileInfo(QUrl(trim.thumbnails().first()).toLocalFile()).absolutePath();
    for (const QString &url : trim.thumbnails())
        QCOMPARE(QFileInfo(QUrl(url).toLocalFile()).absolutePath(), thumbnailDirectory);
}

void RecordingTests::trimCopyProgressAndReset() {
    if (recording::toolPath("ffmpeg").isEmpty()) QSKIP("FFmpeg is needed for the video fixture");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath("copy-progress.mp4");
    QProcess fixture;
    fixture.start(recording::toolPath("ffmpeg"), {"-hide_banner", "-loglevel", "error", "-y",
        "-f", "lavfi", "-i", "testsrc2=size=2560x1440:rate=30:duration=6",
        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", path});
    QVERIFY(fixture.waitForFinished(60000));
    QCOMPARE(fixture.exitCode(), 0);

    QFile source(path);
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray original = QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256);
    source.close();
    TrimSession trim;
    QSignalSpy finalized(&trim, &TrimSession::finalized);
    trim.open(path);
    trim.setDuration(6000);
    QVERIFY(trim.duration() >= 5900);
    const qint64 start = 500, end = trim.duration() - 500;

    trim.exportRange(start, end);
    QVERIFY(trim.busy());
    QCOMPARE(trim.progress(), 0.0);
    trim.cancelExport();
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy(), 15000);
    QCOMPARE(trim.progress(), 0.0);
    QVERIFY(finalized.isEmpty());
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(QCryptographicHash::hash(source.readAll(), QCryptographicHash::Sha256), original);
    source.close();

    QVector<double> observed;
    connect(&trim, &TrimSession::changed, &trim, [&] {
        if (trim.busy()) observed.append(trim.progress());
    });
    QElapsedTimer elapsed;
    elapsed.start();
    trim.exportRange(start, end);
    QVERIFY(trim.busy());
    QCOMPARE(trim.progress(), 0.0);
    QTRY_VERIFY_WITH_TIMEOUT(!trim.busy() || !trim.problem().isEmpty(), 90000);
    QVERIFY2(trim.problem().isEmpty(), qPrintable(trim.problem()));
    QCOMPARE(finalized.size(), 1);
    QCOMPARE(trim.progress(), 0.0);
    qInfo("2560x1440 copy trim and validation: %lld ms", elapsed.elapsed());
    QVERIFY(!observed.isEmpty());
    for (const double progress : observed)
        QVERIFY(progress >= 0.0 && progress <= 1.0);
    trim.open(path);
    QCOMPARE(trim.progress(), 0.0); // The next recording starts without the last export's fraction.
    trim.keepOriginal();
}

void RecordingTests::indicatorPlacement() {
    const QRect primary(0, 0, 1920, 1080);
    const QRect workArea(0, 24, 1920, 1056);
    QCOMPARE(Backend::indicatorGeometry(QRect(4, 4, 12, 12), primary, workArea),
             QRect(0, 24, 360, 360));
    const QRect secondary(-1280, -240, 1280, 800);
    const QRect secondaryWork(-1280, -240, 1280, 760);
    const QRect centered = Backend::indicatorGeometry(QRect(-900, 80, 40, 30), secondary, secondaryWork);
    QCOMPARE(centered.size(), QSize(267, 267));
    QVERIFY(secondaryWork.contains(centered));
    QVERIFY(qAbs(centered.center().x() - QRect(-900, 80, 40, 30).center().x()) <= 1);
    QVERIFY(qAbs(centered.center().y() - QRect(-900, 80, 40, 30).center().y()) <= 1);
    // The input is already in logical coordinates; a Retina backing scale
    // must not double the visual diameter or move it to pixel coordinates.
    QCOMPARE(Backend::indicatorGeometry(QRect(800, 500, 20, 20), QRect(0, 0, 1728, 1117),
                                        QRect(0, 25, 1728, 1092)).size(), QSize(372, 372));
    QCOMPARE(Backend::controlsGeometry(workArea), QRect(790, 36, 340, 58));
    const QRect nearControls = Backend::indicatorGeometry(QRect(940, 30, 40, 40), primary, workArea);
    QVERIFY(workArea.contains(nearControls));
    QVERIFY(!nearControls.intersects(Backend::controlsGeometry(workArea)));
    QCOMPARE(Backend::controlsGeometry(secondaryWork), QRect(-810, -228, 340, 58));
    QCOMPARE(Backend::controlsGeometry(QRect(-40, 20, 180, 40)), QRect(-40, 20, 180, 40));
}

void RecordingTests::recordingArguments() {
    recording::Source windows;
    windows.platform = recording::Platform::Windows;
    windows.pixelRegion = QRect(-1801, 271, 321, 199);
    const QString output = "C:/Clips with spaces/recording.mp4";
    const QStringList args = recording::arguments(windows, output);
    auto value = [&args](const QString &flag) { return args.value(args.indexOf(flag) + 1); };
    QCOMPARE(value("-f"), "gdigrab");
    QCOMPARE(value("-offset_x"), "-1801");
    QCOMPARE(value("-offset_y"), "271");
    QCOMPARE(value("-video_size"), "321x199");
    QCOMPARE(value("-vf"), "pad=ceil(iw/2)*2:ceil(ih/2)*2");
    QCOMPARE(value("-i"), "desktop");
    QCOMPARE(args.last(), output);
    QVERIFY(args.contains("-an"));
    QVERIFY(args.contains("-n"));
    QVERIFY(!args.contains("-y"));
    QVERIFY(!args.contains("-nostdin"));
    QCOMPARE(value("-probesize"), "32");
    QCOMPARE(value("-analyzeduration"), "0");
    QVERIFY(!recording::revealSavedFile("/path/that/does/not/exist.mp4"));

    recording::Source mac;
    mac.platform = recording::Platform::Mac;
    mac.screenIndex = 2;
    mac.relativeRegion = QRectF(0.25, 0.125, 0.5, 0.25);
    const QStringList macArgs = recording::arguments(mac, "/Users/test/Movies/test.mp4");
    QCOMPARE(macArgs.value(macArgs.indexOf("-i") + 1), "Capture screen 2:none");
    const QString filter = macArgs.value(macArgs.indexOf("-vf") + 1);
    QVERIFY(filter.startsWith("crop=round(iw*0.5000000000):round(ih*0.2500000000):round(iw*0.2500000000):round(ih*0.1250000000):exact=1,"));
    QCOMPARE(macArgs.value(macArgs.indexOf("-c:v") + 1), "libx264");
}

void RecordingTests::configuredRecordingRootAndFailureAreIsolated() {
#ifdef Q_OS_WIN
    if (recording::toolPath("ffmpeg").isEmpty())
        QSKIP("FFmpeg is required to exercise the Windows recorder allocation path");
#endif
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString root = temporary.filePath("custom video root");
    Recorder recorder;
    QSignalSpy canceled(&recorder, &Recorder::canceled);
    QSignalSpy errors(&recorder, &Recorder::error);
    recording::Source source;
#ifdef Q_OS_WIN
    source.platform = recording::Platform::Windows;
    source.pixelRegion = QRect(0, 0, 64, 48);
#else
    source.platform = recording::Platform::Mac;
    source.displayId = 0;
    source.relativeRegion = QRectF(0, 0, 0.25, 0.25);
#endif
    recorder.start(source, root);
    QVERIFY(recorder.active());
    const QString allocated = recorder.path();
    QVERIFY(QFileInfo(allocated).isAbsolute());
    const QDate allocatedDate = QDate::currentDate();
    const QString expectedDirectory = QDir(root).filePath(QStringLiteral("%1/%2")
        .arg(QString::number(allocatedDate.year()).rightJustified(4, QLatin1Char('0')))
        .arg(allocatedDate.month()));
    QCOMPARE(QFileInfo(allocated).absolutePath(), expectedDirectory);
    const QString normalizedRoot = QDir::cleanPath(QDir::fromNativeSeparators(QDir(root).absolutePath()));
    const QString normalizedAllocated = QDir::cleanPath(QDir::fromNativeSeparators(allocated));
    QVERIFY(normalizedAllocated.startsWith(normalizedRoot + QLatin1Char('/')));
    recorder.cancel();
    QTRY_VERIFY_WITH_TIMEOUT(!recorder.active(), 5000);
    QCOMPARE(canceled.size(), 1);
    QVERIFY(errors.isEmpty());
    QVERIFY(!QFileInfo::exists(allocated));

    const QString obstructionPath = temporary.filePath("not-a-folder");
    QFile obstruction(obstructionPath);
    QVERIFY(obstruction.open(QIODevice::WriteOnly));
    obstruction.close();
    Recorder failed;
    QSignalSpy failedErrors(&failed, &Recorder::error);
    failed.start(source, obstructionPath);
    QCOMPARE(failedErrors.size(), 1);
    QVERIFY(failedErrors.first().first().toString().contains("folder"));
    QVERIFY(!failed.active());
    QVERIFY(failed.path().isEmpty());
}

void RecordingTests::videoSelectorIsSingleRegion() {
    QImage image(800, 600, QImage::Format_RGB32); image.fill(Qt::blue);
    RegionSelector selector(image, QRect(0, 0, 400, 300), &isolatedRecordingSettings());
    QSignalSpy videoRequest(&selector, &RegionSelector::videoRequested);
    QSignalSpy multiple(&selector, &RegionSelector::multipleRequested);
    QSignalSpy screenshot(&selector, &RegionSelector::selected);
    QSignalSpy video(&selector, &RegionSelector::videoSelected);
    QSignalSpy accepted(&selector, &RegionSelector::accepted);
    selector.show();
    QTest::keyClick(&selector, Qt::Key_V);
    QCOMPARE(videoRequest.size(), 1);
    selector.setVideo(true);
    QTest::keyClick(&selector, Qt::Key_M);
    QCOMPARE(multiple.size(), 0);
    QTest::mousePress(&selector, Qt::LeftButton, Qt::NoModifier, QPoint(30, 40));
    QTest::mouseMove(&selector, QPoint(150, 140));
    QTest::mouseRelease(&selector, Qt::LeftButton, Qt::NoModifier, QPoint(150, 140));
    QCOMPARE(video.size(), 1);
    QCOMPARE(video.first().first().toRectF(), QRectF(30, 40, 120, 100));
    QCOMPARE(screenshot.size(), 0);
    QCOMPARE(accepted.size(), 0);
    selector.setVideo(false);
    QTest::keyClick(&selector, Qt::Key_M);
    QCOMPARE(multiple.size(), 1);
}

void RecordingTests::desktopRecording() {
    if (!qEnvironmentVariableIsSet("SNITT_INTERACTIVE_TESTS"))
        QSKIP("Recording requires an interactive desktop and FFmpeg");
    QVERIFY2(!recording::toolPath("ffmpeg").isEmpty(), "FFmpeg must be installed for recording integration tests");
    QWidget marker;
    marker.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    marker.setStyleSheet("background: #123456;");
    const QRect display = QApplication::primaryScreen()->geometry();
    marker.setGeometry(display.x() + 140, display.y() + 180, 360, 260);
#ifdef Q_OS_MACOS
    QProcess markerProcess;
    const auto markerCleanup = qScopeGuard([&markerProcess] {
        if (markerProcess.state() != QProcess::NotRunning) {
            markerProcess.kill();
            markerProcess.waitForFinished(5000);
        }
    });
    const QString markerTool = QDir(QCoreApplication::applicationDirPath())
        .filePath("../recording_marker/recording_marker");
    QVERIFY2(QFileInfo::exists(markerTool), "Run bin/test to build the external recording marker");
    markerProcess.start(markerTool, {QString::number(marker.x()), QString::number(marker.y()),
                                     QString::number(marker.width()), QString::number(marker.height())});
    QVERIFY(markerProcess.waitForReadyRead(5000));
    QVERIFY(markerProcess.readAllStandardOutput().contains("ready"));
#else
    marker.show(); marker.raise();
    QVERIFY(QTest::qWaitForWindowExposed(&marker));
#endif
    QTest::qWait(100);

    Backend backend(&isolatedRecordingSettings());
#ifdef Q_OS_WIN
    QWindow startupOverlay, controlsOverlay;
    startupOverlay.setFlags(Qt::Tool | Qt::FramelessWindowHint);
    controlsOverlay.setFlags(Qt::Tool | Qt::FramelessWindowHint);
    startupOverlay.setGeometry(display.x() + 160, display.y() + 190, 120, 120);
    controlsOverlay.setGeometry(display.x() + 320, display.y() + 190, 120, 120);
    startupOverlay.setOpacity(0);
    controlsOverlay.setOpacity(0);
    startupOverlay.show(); controlsOverlay.show();
    QVERIFY(QTest::qWaitForWindowExposed(&startupOverlay));
    QVERIFY(QTest::qWaitForWindowExposed(&controlsOverlay));
#endif
    QElapsedTimer startup;
    qint64 processMs = -1, readyMs = -1;
    connect(&backend, &Backend::recordingProcessStarted, this, [&] { processMs = startup.elapsed(); });
    connect(&backend, &Backend::recordingReady, this, [&] { readyMs = startup.elapsed(); });
    QString error;
    connect(&backend, &Backend::error, this, [&error](const QString &message) { error = message; });
    QSignalSpy saved(&backend, &Backend::recordingSaved);
    QApplication::clipboard()->setText("keep clipboard on save");
    backend.capture();
    RegionSelector *selector = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            auto *candidate = qobject_cast<RegionSelector *>(widget);
            if (candidate && candidate->isVisible() && candidate->geometry().contains(marker.geometry().center())) {
                selector = candidate;
                return true;
            }
        }
        return false;
    })(), 5000);
    QTest::keyClick(selector, Qt::Key_V);
    QTest::keyClick(selector, Qt::Key_M); // Must not re-enable multi-region recording.
    const QPoint start = marker.geometry().topLeft() + QPoint(20, 20) - selector->geometry().topLeft();
    const QPoint end = start + QPoint(241, 159);
    QTest::mousePress(selector, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(selector, end);
    startup.start();
    QTest::mouseRelease(selector, Qt::LeftButton, Qt::NoModifier, end);
    QVERIFY2(backend.recording(), qPrintable(error));
#ifdef Q_OS_WIN
    QVERIFY(backend.recordingProtectionPending());
    QVERIFY2(backend.beginProtectedRecording(&startupOverlay, &controlsOverlay), qPrintable(error));
#endif
    QTRY_VERIFY_WITH_TIMEOUT(!backend.startingRecording() || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    qInfo("recording startup: process=%lld ms, first frame/ready=%lld ms", processMs, readyMs);
    QTRY_VERIFY_WITH_TIMEOUT(backend.recordingElapsed() >= 1 || !error.isEmpty(), 6000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    backend.finishRecording();
    QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty() || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(saved.size(), 1);
    QVERIFY(!backend.recording());
    const QString file = saved.first().first().toString();
    QVERIFY(QFileInfo(file).size() > 1000);
    const QFileInfo savedInfo(file);
    const QDate allocatedDate = QDate::fromString(savedInfo.completeBaseName().mid(6, 8), "yyyyMMdd");
    QVERIFY(allocatedDate.isValid());
    const QString expectedDirectory = QDir(isolatedRecordingSettings().videosRoot()).filePath(QStringLiteral("%1/%2")
        .arg(QString::number(allocatedDate.year()).rightJustified(4, QLatin1Char('0')))
        .arg(allocatedDate.month()));
    QCOMPARE(savedInfo.absolutePath(), expectedDirectory);
    QCOMPARE(QApplication::clipboard()->text(), "keep clipboard on save");

    QProcess probe;
    probe.start(recording::toolPath("ffprobe"), {"-v", "error", "-show_streams", "-show_format", "-of", "json", file});
    QVERIFY(probe.waitForFinished(5000));
    QCOMPARE(probe.exitCode(), 0);
    const auto metadata = QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    const auto streams = metadata.value("streams").toArray();
    QCOMPARE(streams.size(), 1);
    const auto stream = streams.first().toObject();
    QCOMPARE(stream.value("codec_name").toString(), "h264");
    QVERIFY(stream.value("width").toInt() >= 241);
    QVERIFY(stream.value("height").toInt() >= 159);
    QCOMPARE(stream.value("width").toInt() % 2, 0);
    QCOMPARE(stream.value("height").toInt() % 2, 0);
    QVERIFY(metadata.value("format").toObject().value("duration").toString().toDouble() >= 1.0);

    QProcess frame;
    frame.start(recording::toolPath("ffmpeg"), {"-v", "error", "-i", file,
                                               "-frames:v", "5", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"});
    QVERIFY(frame.waitForFinished(5000));
    QCOMPARE(frame.exitCode(), 0);
    const QByteArray pixels = frame.readAllStandardOutput();
    const int width = stream.value("width").toInt(), height = stream.value("height").toInt();
    const qsizetype bytesPerFrame = qsizetype(width) * height * 3;
    QVERIFY(bytesPerFrame > 0);
    QVERIFY2(pixels.size() >= bytesPerFrame, "No decoded first frame");
    const QColor expected("#123456");
    // Screen color conversion and lossy 4:2:0 video encoding can change RGB
    // values. Inspect the first frame and all early frames that were decoded.
    for (qsizetype offset = 0; offset + bytesPerFrame <= pixels.size(); offset += bytesPerFrame) {
        const qsizetype center = offset + (qsizetype(height / 2) * width + width / 2) * 3;
        const QColor actual{uchar(pixels[center]), uchar(pixels[center + 1]), uchar(pixels[center + 2])};
        QVERIFY2(qAbs(actual.red() - expected.red()) <= 16, qPrintable(actual.name()));
        QVERIFY2(qAbs(actual.green() - expected.green()) <= 16, qPrintable(actual.name()));
        QVERIFY2(qAbs(actual.blue() - expected.blue()) <= 16, qPrintable(actual.name()));
    }
    QVERIFY(QMetaObject::invokeMethod(backend.trim(), "keepOriginal"));
    QVERIFY(backend.trim()->property("path").toString().isEmpty());
    QVERIFY(QFile::remove(file));

    QSignalSpy canceled(&backend, &Backend::recordingCanceled);
    QApplication::clipboard()->setText("keep clipboard on cancel");
    backend.capture(false, true);
    selector = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            auto *candidate = qobject_cast<RegionSelector *>(widget);
            if (candidate && candidate->isVisible() && candidate->geometry().contains(marker.geometry().center())) {
                selector = candidate;
                return true;
            }
        }
        return false;
    })(), 5000);
    QTest::mousePress(selector, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(selector, end);
    QTest::mouseRelease(selector, Qt::LeftButton, Qt::NoModifier, end);
    QVERIFY2(backend.recording(), qPrintable(error));
#ifdef Q_OS_WIN
    QVERIFY(backend.recordingProtectionPending());
    QVERIFY2(backend.beginProtectedRecording(&startupOverlay, &controlsOverlay), qPrintable(error));
#endif
    QTRY_VERIFY_WITH_TIMEOUT(!backend.startingRecording() || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const QString canceledFile = backend.recordingPath();
    backend.cancelRecording();
    QTRY_COMPARE_WITH_TIMEOUT(canceled.size(), 1, 5000);
    QVERIFY(!QFileInfo::exists(canceledFile));
    QVERIFY(!backend.recording());
    QCOMPARE(saved.size(), 1);
    QCOMPARE(QApplication::clipboard()->text(), "keep clipboard on cancel");
}

#ifdef Q_OS_MACOS
void RecordingTests::cancellationTimeoutDiscards() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    MacRecorder recorder;
    QSignalSpy canceled(&recorder, &MacRecorder::canceled);
    QSignalSpy saved(&recorder, &MacRecorder::saved);
    QSignalSpy error(&recorder, &MacRecorder::error);
    QApplication::clipboard()->setText("keep clipboard on cancel");

    // Cancel while shareable content is still being prepared. Its late callback
    // must have no owner to restart the old capture.
    recording::Source source;
    source.platform = recording::Platform::Mac;
    source.displayId = 0;
    source.relativeRegion = QRectF(0, 0, 0.25, 0.25);
    recorder.start(source, isolatedRecordingSettings().videosRoot());
    QVERIFY(recorder.starting());
    recorder.cancel();
    QCOMPARE(canceled.size(), 1);
    QVERIFY(!recorder.active());
    QTest::qWait(100);
    QCOMPARE(canceled.size(), 1);
    QCOMPARE(saved.size(), 0);
    QCOMPARE(error.size(), 0);

    // Inject the same timeout branch reached when native stop completion is
    // delayed or absent, both before and after the first recorded frame.
    for (const bool firstFrame : {false, true}) {
        const QString path = temporary.filePath(firstFrame ? "after-frame.mp4" : "before-ready.mp4");
        QFile partial(path);
        QVERIFY(partial.open(QIODevice::WriteOnly));
        QVERIFY(partial.write("partial video") > 0);
        partial.close();
        recorder.m_output = path;
        recorder.m_active = true;
        recorder.m_ready = firstFrame;
        recorder.m_firstFrame = firstFrame;
        recorder.m_finishing = true;
        recorder.m_canceling = true;
        recorder.m_recordingFinished = true;
        recorder.m_stopped = false;
        ++recorder.m_generation;
        recorder.fail("injected stop timeout");
        QVERIFY(!recorder.active());
        QVERIFY(!recorder.finishing());
        QVERIFY(!QFileInfo::exists(path));
        QCOMPARE(canceled.size(), firstFrame ? 3 : 2);
        QCOMPARE(saved.size(), 0);
        QCOMPARE(error.size(), 0);
        QCOMPARE(QApplication::clipboard()->text(), "keep clipboard on cancel");
    }

    const quint64 oldGeneration = recorder.m_generation;
    recorder.m_active = true;
    recorder.m_generation = oldGeneration + 1;
    recorder.m_output = temporary.filePath("new-attempt.mp4");
    recorder.nativeStopped(oldGeneration, {});
    recorder.nativeRecordingFinished(oldGeneration);
    recorder.nativeFailed(oldGeneration, "late failure");
    recorder.nativeUserStopped(oldGeneration);
    QVERIFY(recorder.active());
    QCOMPARE(canceled.size(), 3);
    QCOMPARE(saved.size(), 0);
    QCOMPARE(error.size(), 0);
    recorder.reset();
}

void RecordingTests::interactiveCancellationTimeout() {
    if (!qEnvironmentVariableIsSet("SNITT_INTERACTIVE_TESTS"))
        QSKIP("Requires an interactive desktop and ScreenCaptureKit permission");
    QWidget marker;
    marker.setGeometry(QRect(QApplication::primaryScreen()->geometry().topLeft() + QPoint(80, 80),
                             QSize(160, 120)));
    marker.show();
    QVERIFY(QTest::qWaitForWindowExposed(&marker));
    MacRecorder recorder;
    QSignalSpy canceled(&recorder, &MacRecorder::canceled);
    QSignalSpy saved(&recorder, &MacRecorder::saved);
    QSignalSpy error(&recorder, &MacRecorder::error);
    QApplication::clipboard()->setText("keep clipboard on timeout");
    recording::Source source;
    source.platform = recording::Platform::Mac;
    source.displayId = CGMainDisplayID();
    source.relativeRegion = QRectF(0.1, 0.1, 0.2, 0.2);
    recorder.start(source, isolatedRecordingSettings().videosRoot());
    QTRY_VERIFY_WITH_TIMEOUT(recorder.m_ready || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error.isEmpty() ? QString() : error.first().first().toString()));
    QTest::qWait(500);
    const QString canceledPath = recorder.path();
    recorder.cancel();
    recorder.fail("injected stop timeout");
    QCOMPARE(canceled.size(), 1);
    QCOMPARE(saved.size(), 0);
    QCOMPARE(error.size(), 0);
    QVERIFY(!recorder.active());
    QVERIFY(!QFileInfo::exists(canceledPath));

    // A late native stop or recording-finished callback belongs to the old
    // session and must neither recreate its file nor cancel this new attempt.
    recorder.start(source, isolatedRecordingSettings().videosRoot());
    QTRY_VERIFY_WITH_TIMEOUT(recorder.m_ready || !error.isEmpty(), 15000);
    QVERIFY2(error.isEmpty(), qPrintable(error.isEmpty() ? QString() : error.first().first().toString()));
    QVERIFY(recorder.active());
    QTest::qWait(1000);
    QVERIFY(!QFileInfo::exists(canceledPath));
    QVERIFY(recorder.active());
    recorder.cancel();
    QTRY_COMPARE_WITH_TIMEOUT(canceled.size(), 2, 5000);
    QCOMPARE(saved.size(), 0);
    QCOMPARE(error.size(), 0);
    QCOMPARE(QApplication::clipboard()->text(), "keep clipboard on timeout");
}
#endif

QTEST_MAIN(RecordingTests)
#include "recording_tests.moc"
