// SPDX-License-Identifier: Apache-2.0
#include "portfolio/portfolio.hpp"

#include <QObject>

namespace swa::portfolio {

QString no_broker_text() {
    return QObject::tr("Connect a broker to see positions, balances and P&L.\n"
                       "Broker accounts arrive with the Interactive Brokers connection.");
}

}  // namespace swa::portfolio
