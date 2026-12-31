// SPDX-License-Identifier: Apache-2.0
// swa_ui: the slim heading of the watchlist's Chart and Analysis tabs (decisions 0022 D3 and D4, 0025 WA2): the symbol
// shown, then the company name, or for an option row "underlying of <the option>". The name takes what is left, is
// shortened to it and goes first when narrow. The owner adds its own widgets after it.
#pragma once

#include <QWidget>

#include "base/types.hpp"

class QHBoxLayout;
class QLabel;

namespace swa::ui {

class SymbolHeader : public QWidget {
    Q_OBJECT
public:
    explicit SymbolHeader(QWidget* parent = nullptr);
    void add(QWidget* w);  // at the right end
    // `row` as the watchlist has it, `target` what is shown for it (an option's underlying; invalid when none is known).
    void show_row(const Instrument& row, const Instrument& target);
    QString symbol() const;
    const QString& name() const { return full_name_; }  // before it is shortened
    // Why nothing is shown when a row has no target: `what` is "chart" or "analysis".
    static QString empty_reason(const Instrument& row, const QString& what);

protected:
    void showEvent(QShowEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void update_name_text();

    QHBoxLayout* layout_;
    QLabel* symbol_;
    QLabel* name_;
    QString full_name_;
};

}  // namespace swa::ui
