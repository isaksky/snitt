#include <QApplication>
#include <QLocalServer>
#include <QLockFile>
#include <QDir>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QUrl>

#include "editorcanvas.h"
#include "editorsessions.h"
#include "agentmode.h"
#include "appservice.h"
#include "appsettings.h"
#include "playbackclock.h"
#include <QFileInfo>

int main(int argc, char *argv[]) {
    const bool agent = AgentMode::enabled();
    if (agent) {
        // Offscreen windows cannot appear, take focus or add a Dock icon.
        // SNITT_AGENT_SCREENS selects a Qt offscreen screen configuration file.
        const QByteArray screens = qgetenv("SNITT_AGENT_SCREENS");
        qputenv("QT_QPA_PLATFORM", screens.isEmpty() ? QByteArray("offscreen")
                                                     : "offscreen:configfile=" + screens);
    }
    QApplication app(argc, argv);
    app.setApplicationName("snitt");
    app.setApplicationDisplayName("Snitt");
    app.setOrganizationName("snitt");
    app.setQuitOnLastWindowClosed(false);

#ifdef Q_OS_MACOS
    // The packaged playback plugin uses an LGPL-only, software FFmpeg decoder.
    // Select it before QML constructs MediaPlayer; development builds without
    // the private plugin keep Qt's normal backend.
    const QString ffmpegPlugin = QDir(QCoreApplication::applicationDirPath())
        .filePath("../PlugIns/multimedia/libffmpegmediaplugin.dylib");
    if (QFileInfo::exists(ffmpegPlugin)) {
        if (!qEnvironmentVariableIsSet("QT_MEDIA_BACKEND"))
            qputenv("QT_MEDIA_BACKEND", "ffmpeg");
        if (!qEnvironmentVariableIsSet("QT_FFMPEG_DECODING_HW_DEVICE_TYPES"))
            qputenv("QT_FFMPEG_DECODING_HW_DEVICE_TYPES", ",");
    }
#endif

    QStringList args = app.arguments().mid(1);
    for (QString &arg : args)
        if (!arg.startsWith('-')) arg = QFileInfo(arg).absoluteFilePath();
    if (AppService::sendCommand(args)) return 0;
    if (args.contains("--quit")) return 0;
    if (args.contains("--ping")) return 1; // Reports whether an instance runs.
    if (args.contains("--screenshot")) {
        qWarning("--screenshot needs a running Snitt instance.");
        return 1;
    }
    QLockFile lock(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                      .filePath(AppService::serverName() + ".lock"));
    if (!lock.tryLock(0)) {
        for (int i = 0; i < 10; ++i) {
            QThread::msleep(100);
            if (AppService::sendCommand(args)) return 0;
        }
        qWarning("Another Snitt instance is starting or is unresponsive.");
        return 1;
    }
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(AppService::serverName());
    if (!server.listen(AppService::serverName())) return 1;

    QQuickStyle::setStyle("Material");
    qmlRegisterType<EditorCanvas>("Snitt", 1, 0, "EditorCanvas");
    qmlRegisterType<PlaybackClock>("Snitt", 1, 0, "PlaybackClock");

    AppSettings::Paths paths;
    if (agent) {
        const QDir home(AgentMode::home());
        paths.settingsFile = home.filePath(QStringLiteral("config/settings.ini"));
        paths.guideFile = home.filePath(QStringLiteral("config/settings-format.md"));
        paths.defaultPicturesRoot = home.filePath(QStringLiteral("Pictures"));
        paths.defaultVideosRoot = home.filePath(QStringLiteral("Movies"));
    }
    AppSettings settings(paths);
    QQmlApplicationEngine engine;
    EditorSessions editors(&engine, &settings);
    if (!editors.isReady()) return 1;
    QString imagePath;
    for (const auto &arg : args) if (!arg.startsWith('-')) { imagePath = arg; break; }
    AppService service(&server, &editors, &settings, !agent);
    QTimer::singleShot(200, &editors, [&editors, imagePath, args, agent] {
        if (!imagePath.isEmpty()) editors.openImage(QUrl::fromLocalFile(imagePath));
        else if (args.contains("--show")) editors.showEditor();
        else if (!args.contains("--background") && !agent) editors.capture();
    });

    return app.exec();
}
