#pragma once
#include <QDir>
#include <QString>
#include <QtGlobal>

// Agent mode (SNITT_AGENT=1, normally set by bin/agent) runs a private,
// headless instance for coding agents. Its windows render offscreen, it has no
// tray icon or global hotkey, refuses desktop capture (so macOS never asks for
// permission), and uses its own single-instance channel, settings and output
// folders. It can never take focus or touch the user's running Snitt.
namespace AgentMode {
inline bool enabled() { return qEnvironmentVariableIntValue("SNITT_AGENT") == 1; }

// Settings, saved screenshots and recordings live here instead of the user's
// configuration, Pictures and Movies folders.
inline QString home() {
    QString dir = qEnvironmentVariable("SNITT_AGENT_HOME");
    if (dir.isEmpty()) dir = QDir(QDir::tempPath()).filePath(QStringLiteral("snitt-agent"));
    return QDir(dir).absolutePath();
}
}
