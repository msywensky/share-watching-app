// SPDX-License-Identifier: Apache-2.0
#include "ui/symbol_header.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>

namespace swa::ui {

SymbolHeader::SymbolHeader(QWidget* parent) : QWidget(parent) {
    layout_ = new QHBoxLayout(this);
    layout_->setContentsMargins(6, 1, 4, 1);
    layout_->setSpacing(6);
    symbol_ = new QLabel(this);
    QFont bold = symbol_->font();
    bold.setBold(true);
    symbol_->setFont(bold);
    name_ = new QLabel(this);
    name_->setForegroundRole(QPalette::PlaceholderText);
    name_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // takes what is left, and is elided to it
    name_->installEventFilter(this);
    layout_->addWidget(symbol_);
    layout_->addWidget(name_, 1);
}

void SymbolHeader::add(QWidget* w) { layout_->addWidget(w); }

QString SymbolHeader::symbol() const { return symbol_->text(); }

void SymbolHeader::show_row(const Instrument& row, const Instrument& target) {
    if (!target.valid()) {
        symbol_->setText(row.valid() ? row.display_name() : QString("No symbol"));
        symbol_->setForegroundRole(row.valid() ? QPalette::WindowText : QPalette::PlaceholderText);
        full_name_.clear();
    } else {
        symbol_->setText(target.display_name());
        symbol_->setForegroundRole(QPalette::WindowText);
        // An option row shows its underlying, and says so (0022 D3).
        full_name_ = row.valid() && row.is_option() ? "underlying of " + row.display_name() : target.name;
    }
    update_name_text();
}

QString SymbolHeader::empty_reason(const Instrument& row, const QString& what) {
    if (row.valid() && row.is_option()) return "No " + what + " for " + row.display_name() + ": its underlying stock isn't known";
    return "Select a symbol in the watchlist";
}

void SymbolHeader::update_name_text() {
    const QString shown = name_->fontMetrics().elidedText(full_name_, Qt::ElideRight, name_->width());
    name_->setText(shown == QStringLiteral("…") ? QString() : shown);
    name_->setToolTip(full_name_);
}

void SymbolHeader::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    update_name_text();
}

bool SymbolHeader::eventFilter(QObject* o, QEvent* e) {
    if (o == name_ && e->type() == QEvent::Resize) update_name_text();
    return QWidget::eventFilter(o, e);
}

}  // namespace swa::ui
