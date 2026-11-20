#pragma once
#include <QByteArrayView>
#include <QtGlobal>

// Test binaries render offscreen unless SNITT_INTERACTIVE_TESTS or an explicit
// QT_QPA_PLATFORM asks for real windows, so running one directly (for example
// to repeat a single test) never opens windows or takes focus. The native
// fallback keeps packaged probes working: they ship only the native plugin.
namespace {
const bool snittHeadlessTests = [] {
    if (!qEnvironmentVariableIsSet("SNITT_INTERACTIVE_TESTS") && !qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
#if defined(Q_OS_MACOS)
        qputenv("QT_QPA_PLATFORM", "offscreen;cocoa");
#elif defined(Q_OS_WIN)
        qputenv("QT_QPA_PLATFORM", "offscreen;windows");
#else
        qputenv("QT_QPA_PLATFORM", "offscreen;xcb;wayland");
#endif
    }
    return true;
}();
}
