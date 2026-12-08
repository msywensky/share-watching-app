// SPDX-License-Identifier: Apache-2.0
// SWA tests: the Portfolio panel. The transaction-based portfolio was removed in Phase 1; Phase 7
// adds the broker portfolio (docs/ib-alpaca-trading-plan.md).
#include "test_support.hpp"

TEST_CASE("without a broker the Portfolio panel asks the user to connect one", "[portfolio][ui]") {
    TempStores s;
    ui::AppContext ctx;
    ctx.user = s.user.get();
    ctx.market = s.market.get();
    ui::PortfolioPanel panel(ctx);
    auto* label = panel.findChild<QLabel*>("portfolioPlaceholder");
    REQUIRE(label);
    CHECK(label->text() == portfolio::no_broker_text());
    CHECK(label->text().contains("broker", Qt::CaseInsensitive));
}
