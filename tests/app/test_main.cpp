// SPDX-License-Identifier: Apache-2.0
// SWA unit and integration tests (design §20): entry point. Synthetic fixtures only (P21).
#include "test_support.hpp"


int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // Secrets stay in memory: tests never touch the OS keychain (headless CI can't answer a
    // Keychain prompt, and the developer's own entries must not be changed).
    base::SecretStore::set_session_only(true);
    return Catch::Session().run(argc, argv);
}
