// SPDX-License-Identifier: Apache-2.0
#include "ui/option_picker.hpp"

#include <QAbstractItemView>
#include <QComboBox>
#include <QGridLayout>
#include <QLabel>

#include <algorithm>
#include <cmath>

#include "base/format.hpp"
#include "options/options.hpp"
#include "trading/order_service.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/order_form.hpp"
#include "ui/order_ticket.hpp"

namespace swa::ui {

namespace {
bool same_strike(double a, double b) { return std::abs(a - b) < 1e-9; }
// Refills a list only when it differs, and never while it is open: the row being clicked would move.
template <class Items>
void refill(QComboBox* box, const Items& items, const QVariant& chosen) {
    if (box->view()->isVisible()) return;
    bool same = items.size() == box->count();
    for (int i = 0; same && i < items.size(); ++i) same = box->itemText(i) == items[i].first && box->itemData(i) == items[i].second;
    if (!same) {
        box->clear();
        for (const auto& [text, data] : items) box->addItem(text, data);
    }
    int at = -1;
    for (int i = 0; chosen.isValid() && i < items.size(); ++i)
        if (items[i].second == chosen) at = i;
    box->setCurrentIndex(at);
}
}  // namespace

OptionPicker::OptionPicker(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx), stock_(new OrderFormCore(ctx, this)) {
    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);  // the ticket's own two columns
    grid->setVerticalSpacing(4);
    expiry_ = new QComboBox(this);
    expiry_->setObjectName("ticket_expiry");
    right_ = new QComboBox(this);
    right_->setObjectName("ticket_right");
    right_->addItem("Call", true);
    right_->addItem("Put", false);
    strike_ = new QComboBox(this);
    strike_->setObjectName("ticket_strike");
    strike_->setMaxVisibleItems(2 * BracketTicket::kStrikesEachSide + 1);
    auto* half = new QGridLayout();  // the second column's two lists
    half->setHorizontalSpacing(8);
    half->setVerticalSpacing(4);
    auto add = [this](QGridLayout* to, int col, const char* text, QComboBox* box) {
        auto* cap = new QLabel(text, this);
        cap->setObjectName("cap");
        to->addWidget(cap, 0, col);
        to->addWidget(box, 1, col);
        to->setColumnStretch(col, 1);
        wheel_only_with_focus(box);  // a scroll over the ticket never changes what it would buy
    };
    add(grid, 0, "Expiry", expiry_);
    add(half, 0, "Call / Put", right_);
    add(half, 1, "Strike", strike_);
    grid->addLayout(half, 0, 1, 2, 1);
    grid->setColumnStretch(1, 1);
    // `activated` is the owner's pick alone: filling a list never changes the contract.
    connect(expiry_, &QComboBox::activated, this, &OptionPicker::pick_expiry);
    connect(right_, &QComboBox::activated, this, &OptionPicker::pick_right);
    connect(strike_, &QComboBox::activated, this, &OptionPicker::pick_strike);
    connect(stock_, &OrderFormCore::quote_changed, this, &OptionPicker::follow);
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &OptionPicker::follow);
    // The app's chain provider can change in Settings → Brokers, and the old one is then destroyed: this chain follows at
    // once (the app's chain says so before the old provider goes), as the bracket ticket's does.
    if (ctx_.chain)
        connect(ctx_.chain, &options::OptionChainService::spec_changed, this, [this] {
            if (chain_ && ctx_.chain && chain_->provider() != ctx_.chain->provider()) chain_->set_provider(ctx_.chain->provider());
        });
}

OptionPicker::~OptionPicker() = default;

bool OptionPicker::available(const AppContext& ctx) {
    return ctx.chain && ctx.chain->provider() && ctx.hub && ctx.master && ctx.calendar;
}

void OptionPicker::make_chain() {
    chain_ = std::make_unique<options::OptionChainService>(*ctx_.hub, *ctx_.master, *ctx_.calendar);
    chain_->set_strike_count(0);  // every strike has its row: the list shows those around the stock's price
    chain_->set_provider(ctx_.chain->provider());
    connect(chain_.get(), &options::OptionChainService::spec_changed, this, &OptionPicker::on_spec);
    connect(chain_.get(), &options::OptionChainService::rows_changed, this, &OptionPicker::on_rows);
    connect(chain_.get(), &options::OptionChainService::status_changed, this, &OptionPicker::status_changed);
}

void OptionPicker::start(const Instrument& in) {
    // The chain is kept from one ticket to the next on the same stock, with the expiries it has, unless it failed.
    const InstrumentId und = in.is_option() ? in.underlying : in.id;
    const bool keep = chain_ && und && chain_->underlying().id == und && !chain_->expiries().isEmpty() &&
                      (!chain_->rows().isEmpty() || chain_->loading());
    on_ = true;
    if (keep) {
        on_spec();
        on_rows();
    } else {
        make_chain();
        chain_->set_underlying(in);  // an option's is its stock
    }
    watch_stock();
}

void OptionPicker::show_contract(const Instrument& option) {
    contract_ = option;
    call_ = option.right != QChar('P');
    show_right();
    root_ = option.option_root;
    want_expiry_ = {};
    want_strike_ = fallback_ = kNaN;
    start(option);
    fill_expiries();
    fill_strikes();
}

void OptionPicker::choose(const Instrument& stock, bool call, double price) {
    contract_ = {};
    call_ = call;
    show_right();
    root_.clear();
    want_expiry_ = {};
    want_strike_ = kNaN;
    fallback_ = price;
    start(stock);
    fill_expiries();
    fill_strikes();
}

void OptionPicker::stop() {
    on_ = false;
    contract_ = {};
    stock_->release_quote();
    timer_.stop();
}

double OptionPicker::stock_price() const { return stock_price_now(stock_->quote(), fallback_); }

void OptionPicker::watch_stock() {
    stock_->release_quote();
    timer_.stop();
    if (!on_ || !chain_) return;
    stock_->set_instrument(chain_->underlying());  // also while hidden: the first strike is judged by this stock's price
    if (!isVisible()) return;
    stock_->watch_quote();
    timer_.start();
}

void OptionPicker::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    watch_stock();
}

void OptionPicker::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    stock_->release_quote();  // a closed ticket holds no demand
    timer_.stop();
}

void OptionPicker::on_spec() {
    if (!on_ || !chain_) return;
    if (stock_->instrument().id != chain_->underlying().id) watch_stock();
    const auto list = chain_->expiries();
    if (!list.isEmpty()) {
        if (!contract_.valid() && !list.contains(want_expiry_)) want_expiry_ = default_bracket_expiry(list, chain_->today());
        // The chain starts on the first listed. A contract whose expiry isn't listed any more stays alone in the lists.
        if (const QDate e = expiry(); list.contains(e) && e != chain_->expiry()) {
            chain_->set_expiry(e);
            chain_->flush_expiry();
        }
        const QString root = root_.isEmpty() ? options::default_root(chain_->spec(), chain_->underlying().symbol()) : root_;
        const auto& roots = chain_->spec().roots;
        if (std::any_of(roots.cbegin(), roots.cend(), [&](const auto& r) { return r.root == root; })) chain_->set_root(root);
    }
    fill_expiries();
    fill_strikes();
    Q_EMIT status_changed();
}

void OptionPicker::on_rows() {
    if (!on_) return;
    try_choose();
    fill_strikes();
}

void OptionPicker::follow() {
    if (!on_) return;
    try_choose();
    fill_expiries();  // skipped while a list was open
    fill_strikes();
}

QVector<OptionPicker::Listed> OptionPicker::listed() const {
    QVector<Listed> out;
    if (!chain_ || chain_->expiry() != expiry()) return out;  // still another expiry's
    for (const auto& r : chain_->rows())
        if (const Instrument& in = call_ ? r.call : r.put; in.valid()) out.push_back({r.strike, in});
    return out;
}

void OptionPicker::try_choose() {
    if (!choosing()) return;
    const auto rows = listed();
    if (rows.isEmpty()) return;
    QVector<double> strikes;
    for (const auto& r : rows) strikes.push_back(r.strike);
    int at = -1;
    if (std::isfinite(want_strike_)) {
        at = options::nearest_strike(strikes, want_strike_);
    } else {
        const double price = stock_price();
        at = options::strike_beyond(strikes, price, call_);
        if (at < 0) at = options::nearest_strike(strikes, price);  // none out of the money; without a price, none at all
    }
    if (at < 0) return;
    contract_ = rows[at].option;
    want_strike_ = kNaN;
    fill_expiries();
    fill_strikes();
    Q_EMIT contract_changed();
}

void OptionPicker::fill_expiries() {
    if (!on_ || !chain_) return;
    auto list = chain_->expiries();
    if (contract_.valid() && !list.contains(contract_.expiry)) {
        list.push_back(contract_.expiry);
        std::sort(list.begin(), list.end());
    }
    QVector<QPair<QString, QVariant>> items;
    for (const auto& e : list) items.push_back({expiry_label(e, chain_->today()), e});
    refill(expiry_, items, expiry());
}

void OptionPicker::fill_strikes() {
    if (!on_) return;
    QVector<double> strikes;
    for (const auto& r : listed()) strikes.push_back(r.strike);
    const auto [first, last] = options::strikes_around(strikes, stock_price(), BracketTicket::kStrikesEachSide);
    strikes = strikes.mid(first, last - first);
    // The contract's own strike is always there, wherever the price has gone.
    if (contract_.valid() && std::none_of(strikes.cbegin(), strikes.cend(), [&](double k) { return same_strike(k, contract_.strike); })) {
        strikes.push_back(contract_.strike);
        std::sort(strikes.begin(), strikes.end());
    }
    QVector<QPair<QString, QVariant>> items;
    QVariant chosen;
    for (const double k : strikes) {
        items.push_back({fmt::strike(k), k});
        if (contract_.valid() && same_strike(k, contract_.strike)) chosen = k;
    }
    refill(strike_, items, chosen);
}

void OptionPicker::show_right() { right_->setCurrentIndex(right_->findData(call_)); }

void OptionPicker::pick_expiry(int row) {
    if (const QDate e = expiry_->itemData(row).toDate(); e.isValid()) choose_again(e, call_);
}

void OptionPicker::pick_right(int row) {
    if (row >= 0) choose_again(expiry(), right_->itemData(row).toBool());  // no expiry yet: the chain is still to come
}

void OptionPicker::choose_again(const QDate& e, bool call) {
    if (!on_ || !chain_) return;
    const bool failed = chain_->rows().isEmpty() && !chain_->loading();
    if (e == expiry() && call == call_ && (contract_.valid() || !failed)) return;
    // No contract until the new one's strikes are there: nothing can be sent for the old one meanwhile.
    if (contract_.valid()) want_strike_ = contract_.strike;
    want_expiry_ = e;
    call_ = call;
    show_right();
    contract_ = {};
    Q_EMIT contract_changed();
    if (failed) {  // asked again from the start
        const Instrument stock = chain_->underlying();
        make_chain();
        chain_->set_underlying(stock);
    } else {
        chain_->set_expiry(e);
        chain_->flush_expiry();
    }
    on_rows();
    Q_EMIT status_changed();
}

void OptionPicker::pick_strike(int row) {
    const double k = strike_->itemData(row).toDouble();
    if (!on_ || row < 0 || (contract_.valid() && same_strike(contract_.strike, k))) return;
    for (const auto& r : listed()) {
        if (!same_strike(r.strike, k)) continue;
        contract_ = r.option;
        want_strike_ = kNaN;
        Q_EMIT contract_changed();
        return;
    }
    fill_strikes();  // not in the chain any more: back to the contract in force
}

bool OptionPicker::waiting() const { return choosing() && chain_ && (chain_->loading() || !listed().isEmpty()); }

QString OptionPicker::title() const {
    return QString("%1 %2").arg(chain_ ? chain_->underlying().symbol() : QString(), call_ ? "call" : "put");
}

QString OptionPicker::status() const {
    if (!choosing() || !chain_) return {};
    const QString sym = chain_->underlying().symbol();
    if (!listed().isEmpty()) return QString("Waiting for %1's price. Or pick a strike.").arg(sym);
    if (!chain_->status().isEmpty()) return chain_->status();
    if (chain_->loading()) return QString("Loading contracts…");
    return QString("No %1 %2 is listed for this expiry. Pick another.").arg(sym, call_ ? "call" : "put");
}

}  // namespace swa::ui
