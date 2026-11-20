#pragma once
#include <QObject>
#include <QLocalServer>
#include <QSystemTrayIcon>
#include <QMenu>
#include "globalhotkey.h"
#include "appsettings.h"
class EditorSessions;

class AppService : public QObject {
    Q_OBJECT
public:
    explicit AppService(QLocalServer *server, EditorSessions *editors, AppSettings *settings,
                        bool desktopIntegration = true, QObject *parent = nullptr);
    static QString serverName();
    static bool sendCommand(const QStringList &arguments);
private:
    void dispatch(const QStringList &arguments);
    void notify(const QString &title, const QString &message);
    EditorSessions *m_editors;
    AppSettings *m_settings;
    bool m_desktop;
    GlobalHotkey m_hotkey;
    QMenu m_menu;
    QSystemTrayIcon m_tray;
    QAction *m_hotkeyAction = nullptr;
};
