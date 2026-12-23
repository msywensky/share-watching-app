// SPDX-License-Identifier: Apache-2.0
// SWA unit and integration tests (design §20): entry point. Synthetic fixtures only (P21).
#include "test_support.hpp"


int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // The docking library picks its floating-window kind from XDG_SESSION_TYPE, whatever the Qt platform.
    // Under "offscreen" its Wayland kind closes the window it floats, so a run on a Wayland desktop failed
    // where CI passed. The app runs through XWayland on Wayland (app/platform.hpp); test the same path.
    qunsetenv("XDG_SESSION_TYPE");
    // One locale on every machine, so the expected number texts are the same on each. SWA_TEST_LOCALE runs the suite in
    // another ("de_DE"): the tests that compare US English literals then fail, and nothing else should.
    const QByteArray locale = qgetenv("SWA_TEST_LOCALE");
    QLocale::setDefault(locale.isEmpty() ? QLocale(QLocale::English, QLocale::UnitedStates) : QLocale(QString::fromLatin1(locale)));
    QApplication app(argc, argv);
    // Secrets stay in memory: tests never touch the OS keychain (headless CI can't answer a
    // Keychain prompt, and the developer's own entries must not be changed).
    base::SecretStore::set_session_only(true);
    return Catch::Session().run(argc, argv);
}
