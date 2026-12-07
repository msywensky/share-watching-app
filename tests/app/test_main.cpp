// SPDX-License-Identifier: Apache-2.0
// SWA unit and integration tests (design §20): entry point. Synthetic fixtures only (P21).
#include "test_support.hpp"


int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    return Catch::Session().run(argc, argv);
}
