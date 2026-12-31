// SPDX-License-Identifier: Apache-2.0
// swa_ui: the order ticket's expiry, call/put and strike lists (decision 0014, amendments 2026-12-28 and 2026-12-30).
// They name the option a new order is for: the contract the ticket was opened on, or, from a chart's "Buy SYMBOL call…"
// and "put…", the nearest strike out of the money once the chain and the stock's price are there. A chosen contract
// changes only when the owner picks another; the lists follow the price around it.
#pragma once

#include <QDate>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include <memory>

#include "market/market.hpp"
#include "ui/app_context.hpp"

class QComboBox;

namespace swa::options {
class OptionChainService;
}

namespace swa::ui {

class OrderFormCore;

class OptionPicker : public QWidget {
    Q_OBJECT
public:
    explicit OptionPicker(AppContext& ctx, QWidget* parent = nullptr);
    ~OptionPicker() override;
    static bool available(const AppContext& ctx);  // there is an option chain to pick from
    // The lists for a contract the ticket already has.
    void show_contract(const Instrument& option);
    // A call or a put on `stock`, not chosen yet: the first expiry after today and the nearest strike above (a call) or
    // below (a put) the stock's price. `price` stands in while the stock has no quote.
    void choose(const Instrument& stock, bool call, double price);
    void stop();  // a stock's ticket, or Modify: nothing to pick

    bool on() const { return on_; }
    const Instrument& contract() const { return contract_; }
    // The ticket waits for a contract: nothing can be sent.
    bool choosing() const { return on_ && !contract_.valid(); }
    bool waiting() const;      // for the chain or a price, rather than for the owner
    QString status() const;    // what it waits for, while choosing
    QString title() const;     // "AAPL call", while choosing
    QComboBox* expiry_box() const { return expiry_; }
    QComboBox* right_box() const { return right_; }  // its data: true for a call
    QComboBox* strike_box() const { return strike_; }

Q_SIGNALS:
    void contract_changed();  // contract() is another one, or none until the strikes it is picked from are there
    void status_changed();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    struct Listed {
        double strike;
        Instrument option;
    };
    void start(const Instrument& in);
    void make_chain();
    void on_spec();           // the chain's expiries came or changed: its expiry and root are set to the ones wanted
    void on_rows();
    void follow();            // each second, and with the stock's quote
    void try_choose();
    void fill_expiries();
    void fill_strikes();
    void show_right();
    void pick_expiry(int row);
    void pick_right(int row);
    void pick_strike(int row);
    void choose_again(const QDate& expiry, bool call);
    void watch_stock();
    double stock_price() const;
    QDate expiry() const { return contract_.valid() ? contract_.expiry : want_expiry_; }
    QVector<Listed> listed() const;  // every strike of the chosen expiry with a contract of this right, sorted

    AppContext& ctx_;
    std::unique_ptr<options::OptionChainService> chain_;  // its own, never active: it subscribes nothing
    OrderFormCore* stock_;                                // the stock's quote, held while the lists are on show
    bool on_{false};
    bool call_{true};
    Instrument contract_;
    QString root_;               // the contract's option class; empty: the chain's default
    QDate want_expiry_;          // the expiry to choose from while there is no contract
    double want_strike_{kNaN};   // after another expiry or right was picked: the strike to stay nearest to
    double fallback_{kNaN};
    QTimer timer_;
    QComboBox* expiry_;
    QComboBox* right_;
    QComboBox* strike_;
};

}  // namespace swa::ui
