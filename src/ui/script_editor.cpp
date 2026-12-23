// SPDX-License-Identifier: Apache-2.0
#include "ui/script_editor.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QShortcut>
#include <QSplitter>
#include <QTabWidget>
#include <QTextBlock>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "ui/dialogs.hpp"

namespace swa::ui {

// ================================================================ highlighter
CppHighlighter::CppHighlighter(QTextDocument* doc, bool dark) : QSyntaxHighlighter(doc) {
    auto fmt = [](QColor c, bool bold = false, bool italic = false) {
        QTextCharFormat f;
        f.setForeground(c);
        if (bold) f.setFontWeight(QFont::Bold);
        f.setFontItalic(italic);
        return f;
    };
    const QColor kw = dark ? QColor(86, 156, 214) : QColor(0, 0, 200);
    const QColor type = dark ? QColor(78, 201, 176) : QColor(43, 145, 175);
    const QColor str = dark ? QColor(206, 145, 120) : QColor(163, 21, 21);
    const QColor num = dark ? QColor(181, 206, 168) : QColor(9, 134, 88);
    const QColor pre = dark ? QColor(197, 134, 192) : QColor(128, 0, 128);
    const QColor com = dark ? QColor(106, 153, 85) : QColor(0, 128, 0);
    const QColor macro = dark ? QColor(220, 220, 170) : QColor(121, 94, 38);
    QStringList kws = {"alignas", "auto", "bool", "break", "case", "catch", "char", "class", "const", "constexpr", "continue",
                       "default", "delete", "do", "double", "else", "enum", "explicit", "false", "final", "float", "for", "if",
                       "inline", "int", "long", "namespace", "new", "noexcept", "nullptr", "operator", "override", "private",
                       "protected", "public", "return", "short", "signed", "sizeof", "static", "static_cast", "struct", "switch",
                       "template", "this", "throw", "true", "try", "typename", "unsigned", "using", "virtual", "void", "while"};
    for (const auto& k : kws) rules_.push_back({QRegularExpression("\\b" + k + "\\b"), fmt(kw, true)});
    rules_.push_back({QRegularExpression("\\b(trading|std|Series|Result|Value|Input|Color|PlotStyle|Shape|Location|StudyBuilder|BarContext|IStudy|StateCell|LineStyle|chart|ta|signals|colors)\\b"), fmt(type)});
    rules_.push_back({QRegularExpression("\\bTRADING_[A-Z_]+\\b"), fmt(macro, true)});
    rules_.push_back({QRegularExpression("\\b[0-9]+(\\.[0-9]+)?([eE][-+]?[0-9]+)?[fFuUlL]*\\b"), fmt(num)});
    rules_.push_back({QRegularExpression("^\\s*#\\s*[a-z]+.*$"), fmt(pre)});
    rules_.push_back({QRegularExpression("\"([^\"\\\\]|\\\\.)*\""), fmt(str)});
    rules_.push_back({QRegularExpression("'([^'\\\\]|\\\\.)'"), fmt(str)});
    comment_ = fmt(com, false, true);
    rules_.push_back({QRegularExpression("//[^\n]*"), comment_});
}

void CppHighlighter::highlightBlock(const QString& text) {
    for (const auto& r : rules_) {
        auto it = r.re.globalMatch(text);
        while (it.hasNext()) {
            auto m = it.next();
            setFormat(int(m.capturedStart()), int(m.capturedLength()), r.fmt);
        }
    }
    setCurrentBlockState(0);
    int start = previousBlockState() == 1 ? 0 : int(text.indexOf(ml_start_));
    while (start >= 0) {
        const auto m = ml_end_.match(text, start);
        int end = m.hasMatch() ? int(m.capturedEnd()) : -1;
        int len;
        if (end < 0) {
            setCurrentBlockState(1);
            len = int(text.length()) - start;
        } else {
            len = end - start;
        }
        setFormat(start, len, comment_);
        start = end < 0 ? -1 : int(text.indexOf(ml_start_, end));
    }
}

// ================================================================ code editor
namespace {
class Gutter : public QWidget {
public:
    explicit Gutter(CodeEditor* e) : QWidget(e), e_(e) {}
    QSize sizeHint() const override { return QSize(e_->gutter_width(), 0); }

protected:
    void paintEvent(QPaintEvent* ev) override { e_->paint_gutter(ev); }

private:
    CodeEditor* e_;
};
}  // namespace

CodeEditor::CodeEditor(QWidget* parent) : QPlainTextEdit(parent) {
    QFont f("Consolas");
    f.setStyleHint(QFont::Monospace);
    f.setPointSize(10);
    setFont(f);
    setTabStopDistance(QFontMetricsF(f).horizontalAdvance(' ') * 4);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    gutter_ = new Gutter(this);
    connect(this, &QPlainTextEdit::blockCountChanged, this, [this] { setViewportMargins(gutter_width(), 0, 0, 0); });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect& r, int dy) {
        if (dy) gutter_->scroll(0, dy);
        else gutter_->update(0, r.y(), gutter_->width(), r.height());
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, &CodeEditor::update_extra);
    setViewportMargins(gutter_width(), 0, 0, 0);
    update_extra();
}

int CodeEditor::gutter_width() const {
    int digits = 1, max = std::max(1, blockCount());
    while (max >= 10) {
        max /= 10;
        ++digits;
    }
    return 14 + fontMetrics().horizontalAdvance('9') * std::max(3, digits);
}

void CodeEditor::resizeEvent(QResizeEvent* e) {
    QPlainTextEdit::resizeEvent(e);
    const QRect cr = contentsRect();
    gutter_->setGeometry(QRect(cr.left(), cr.top(), gutter_width(), cr.height()));
}

void CodeEditor::paint_gutter(QPaintEvent* e) {
    QPainter p(gutter_);
    p.fillRect(e->rect(), palette().window().color().darker(110));
    QTextBlock block = firstVisibleBlock();
    int n = block.blockNumber();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());
    QSet<int> err_lines;
    for (const auto& s : problem_marks_) err_lines.insert(s.cursor.blockNumber());
    while (block.isValid() && top <= e->rect().bottom()) {
        if (block.isVisible() && bottom >= e->rect().top()) {
            p.setPen(err_lines.contains(n) ? QColor(239, 83, 80) : palette().text().color().lighter(150));
            p.drawText(0, top, gutter_->width() - 6, fontMetrics().height(), Qt::AlignRight, QString::number(n + 1));
        }
        block = block.next();
        top = bottom;
        bottom = top + qRound(blockBoundingRect(block).height());
        ++n;
    }
}

void CodeEditor::update_extra() {
    QList<QTextEdit::ExtraSelection> sel = problem_marks_;
    QTextEdit::ExtraSelection cur;
    cur.format.setBackground(palette().base().color().lighter(115));
    cur.format.setProperty(QTextFormat::FullWidthSelection, true);
    cur.cursor = textCursor();
    cur.cursor.clearSelection();
    sel.prepend(cur);
    // Bracket matching.
    const QString text = toPlainText();
    const int pos = textCursor().position();
    auto match = [&](int at) {
        if (at < 0 || at >= text.size()) return;
        const QChar c = text[at];
        const QString open = "([{", close = ")]}";
        int dir = 0, idx = open.indexOf(c);
        if (idx >= 0) dir = 1;
        else if ((idx = close.indexOf(c)) >= 0) dir = -1;
        if (!dir) return;
        const QChar a = dir > 0 ? open[idx] : close[idx], b = dir > 0 ? close[idx] : open[idx];
        int depth = 0;
        for (int i = at; i >= 0 && i < text.size(); i += dir) {
            if (text[i] == a) ++depth;
            else if (text[i] == b && --depth == 0) {
                for (int k : {at, i}) {
                    QTextEdit::ExtraSelection s;
                    s.format.setBackground(QColor(100, 100, 180, 120));
                    s.cursor = textCursor();
                    s.cursor.setPosition(k);
                    s.cursor.setPosition(k + 1, QTextCursor::KeepAnchor);
                    sel.append(s);
                }
                return;
            }
        }
    };
    match(pos);
    match(pos - 1);
    setExtraSelections(sel);
}

void CodeEditor::set_problems(const QVector<scripting::Problem>& problems, const QString& file_suffix) {
    problem_marks_.clear();
    for (const auto& pr : problems) {
        if (!pr.file.endsWith(file_suffix) || pr.line <= 0) continue;
        QTextEdit::ExtraSelection s;
        s.format.setUnderlineStyle(QTextCharFormat::WaveUnderline);
        s.format.setUnderlineColor(pr.severity == "error" ? QColor(239, 83, 80) : QColor(255, 193, 7));
        s.format.setToolTip(pr.message);
        QTextBlock b = document()->findBlockByNumber(pr.line - 1);
        s.cursor = QTextCursor(b);
        s.cursor.movePosition(QTextCursor::StartOfBlock);
        s.cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        problem_marks_.append(s);
    }
    update_extra();
    gutter_->update();
}

void CodeEditor::goto_line(int line, int col) {
    QTextCursor c(document()->findBlockByNumber(std::max(0, line - 1)));
    c.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, std::max(0, col - 1));
    setTextCursor(c);
    centerCursor();
    setFocus();
}

void CodeEditor::keyPressEvent(QKeyEvent* e) {
    if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && !isReadOnly()) {
        // Auto-indent: keep the current line's indentation, add one level after '{'.
        const QString line = textCursor().block().text();
        QString indent;
        for (QChar c : line) {
            if (c == ' ' || c == '\t') indent += c;
            else break;
        }
        if (line.trimmed().endsWith('{')) indent += "    ";
        QPlainTextEdit::keyPressEvent(e);
        insertPlainText(indent);
        return;
    }
    if (e->key() == Qt::Key_Tab && !isReadOnly()) {
        insertPlainText("    ");
        return;
    }
    QPlainTextEdit::keyPressEvent(e);
}

// ================================================================ script editor
ScriptEditor::ScriptEditor(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* bar = new QHBoxLayout();
    auto mk = [this](const QString& t, const QString& tip) {
        auto* b = new QToolButton(this);
        b->setText(t);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        return b;
    };
    auto* nw = mk("New…", "New indicator from a template");
    auto* sv = mk("Save", "Save (Ctrl+S)");
    auto* bd = mk("Build", "Build and hot-reload (Ctrl+B)");
    auto* dup = mk("Duplicate to My Scripts", "Copy a built-in into your scripts as an editable indicator");
    auto* ext = mk("Open externally", "Open the source in the default external editor");
    auto* fnd = mk("Find", "Find / replace (Ctrl+F)");
    build_on_save_ = new QCheckBox("Build on save", this);
    build_on_save_->setChecked(store::get_setting(*ctx_.user, store::keys::build_on_save));
    status_ = new QLabel(this);
    for (auto* w : {nw, sv, bd, dup, ext, fnd}) bar->addWidget(w);
    bar->addWidget(build_on_save_);
    bar->addWidget(status_, 1);
    v->addLayout(bar);
    find_bar_ = new QWidget(this);
    auto* fb = new QHBoxLayout(find_bar_);
    fb->setContentsMargins(0, 0, 0, 0);
    find_ = new QLineEdit(find_bar_);
    find_->setPlaceholderText("Find");
    replace_ = new QLineEdit(find_bar_);
    replace_->setPlaceholderText("Replace with");
    auto* next = mk("Next", "Find next");
    auto* prev = mk("Prev", "Find previous");
    auto* rep = mk("Replace", "Replace the current match");
    fb->addWidget(find_);
    fb->addWidget(next);
    fb->addWidget(prev);
    fb->addWidget(replace_);
    fb->addWidget(rep);
    find_bar_->hide();
    v->addWidget(find_bar_);
    auto* split = new QSplitter(Qt::Vertical, this);
    tabs_ = new QTabWidget(split);
    tabs_->setTabsClosable(true);
    auto* bottom = new QTabWidget(split);
    problems_ = new QListWidget(bottom);
    log_ = new QPlainTextEdit(bottom);
    log_->setReadOnly(true);
    log_->setFont(QFont("Consolas", 9));
    bottom->addTab(problems_, "Problems");
    bottom->addTab(log_, "Build log");
    split->addWidget(tabs_);
    split->addWidget(bottom);
    split->setStretchFactor(0, 4);
    split->setStretchFactor(1, 1);
    v->addWidget(split, 1);
    connect(nw, &QToolButton::clicked, this, &ScriptEditor::new_indicator);
    connect(sv, &QToolButton::clicked, this, &ScriptEditor::save);
    connect(bd, &QToolButton::clicked, this, &ScriptEditor::build);
    connect(dup, &QToolButton::clicked, this, &ScriptEditor::duplicate);
    connect(ext, &QToolButton::clicked, this, [this] {
        if (auto* e = current()) QDesktopServices::openUrl(QUrl::fromLocalFile(e->path));
    });
    connect(fnd, &QToolButton::clicked, this, [this] {
        find_bar_->setVisible(!find_bar_->isVisible());
        find_->setFocus();
    });
    connect(next, &QToolButton::clicked, this, [this] { find_next(false); });
    connect(prev, &QToolButton::clicked, this, [this] { find_next(true); });
    connect(find_, &QLineEdit::returnPressed, this, [this] { find_next(false); });
    connect(rep, &QToolButton::clicked, this, &ScriptEditor::replace_one);
    connect(build_on_save_, &QCheckBox::toggled, this, [this](bool on) { store::set_setting(*ctx_.user, store::keys::build_on_save, on); });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int i) {
        auto* e = qobject_cast<CodeEditor*>(tabs_->widget(i));
        if (e && e->document()->isModified() &&
            QMessageBox::question(this, "Close", "Discard unsaved changes?") != QMessageBox::Yes)
            return;
        tabs_->removeTab(i);
        if (e) e->deleteLater();
    });
    connect(problems_, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
        const QString file = it->data(Qt::UserRole).toString();
        const int line = it->data(Qt::UserRole + 1).toInt(), col = it->data(Qt::UserRole + 2).toInt();
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* e = qobject_cast<CodeEditor*>(tabs_->widget(i));
            if (e && QFileInfo(file).fileName() == QFileInfo(e->path).fileName()) {
                tabs_->setCurrentIndex(i);
                e->goto_line(line, col);
                return;
            }
        }
    });
    auto* s = new QShortcut(QKeySequence::Save, this);
    connect(s, &QShortcut::activated, this, &ScriptEditor::save);
    auto* b = new QShortcut(QKeySequence("Ctrl+B"), this);
    connect(b, &QShortcut::activated, this, &ScriptEditor::build);
    auto* f = new QShortcut(QKeySequence::Find, this);
    connect(f, &QShortcut::activated, this, [this] {
        find_bar_->show();
        find_->setFocus();
    });
}

CodeEditor* ScriptEditor::current() const { return qobject_cast<CodeEditor*>(tabs_->currentWidget()); }

void ScriptEditor::open_script(const QString& script_id) {
    auto s = ctx_.scripts->find(script_id);
    if (!s) {
        QMessageBox::warning(this, "Edit script", "The script source for '" + script_id + "' was not found. Use Locate… in Settings to point SWA at it.");
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* e = qobject_cast<CodeEditor*>(tabs_->widget(i));
        if (e && e->script_id == script_id) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto* e = new CodeEditor(tabs_);
    e->path = s->source();
    e->script_id = s->id;
    QFile file(e->path);
    if (file.open(QIODevice::ReadOnly)) e->setPlainText(QString::fromUtf8(file.readAll()));
    e->document()->setModified(false);
    e->read_only_builtin = s->builtin;
    e->setReadOnly(s->builtin);
    new CppHighlighter(e->document(), palette().window().color().lightness() < 128);
    const int idx = tabs_->addTab(e, (s->builtin ? "\U0001F512 " : "") + s->name);
    tabs_->setTabToolTip(idx, e->path + (s->builtin ? "\nBuilt-in (read-only): use Duplicate to My Scripts to edit a copy" : ""));
    tabs_->setCurrentIndex(idx);
    connect(e->document(), &QTextDocument::modificationChanged, this, [this, e](bool m) {
        const int i = tabs_->indexOf(e);
        if (i < 0) return;
        QString t = tabs_->tabText(i);
        if (m && !t.endsWith('*')) tabs_->setTabText(i, t + "*");
        else if (!m && t.endsWith('*')) tabs_->setTabText(i, t.left(t.size() - 1));
    });
    status_->setText(s->builtin ? "Built-in script (read-only). It is built and loaded through the same pipeline as your own scripts."
                                : "Your script. Ctrl+S saves" + QString(build_on_save_->isChecked() ? " and builds" : "") + "; Ctrl+B builds.");
}

void ScriptEditor::save() {
    auto* e = current();
    if (!e || e->read_only_builtin) return;
    QFile f(e->path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, "Save", "Cannot write " + e->path);
        return;
    }
    f.write(e->toPlainText().toUtf8());
    f.close();
    e->document()->setModified(false);
    if (build_on_save_->isChecked()) build();
}

void ScriptEditor::build() {
    auto* e = current();
    if (!e) return;
    if (e->document()->isModified() && !e->read_only_builtin) {
        QFile f(e->path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(e->toPlainText().toUtf8());
            e->document()->setModified(false);
        }
    }
    log_->clear();
    problems_->clear();
    status_->setText("Building " + e->script_id + "…");
    if (ctx_.rebuild_script) ctx_.rebuild_script(e->script_id);
}

void ScriptEditor::build_output(const QString& id, const QString& text) {
    auto* e = current();
    if (e && e->script_id == id) log_->appendPlainText(text.trimmed());
}

void ScriptEditor::build_finished(const scripting::BuildResult& r) {
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* e = qobject_cast<CodeEditor*>(tabs_->widget(i));
        if (!e || e->script_id != r.script_id) continue;
        e->set_problems(r.problems, QFileInfo(e->path).fileName());
        if (tabs_->currentWidget() == e) {
            if (!r.log.isEmpty()) log_->setPlainText(r.log);
            problems_->clear();
            for (const auto& p : r.problems) {
                auto* it = new QListWidgetItem(QString("%1  %2:%3:%4  %5").arg(p.severity, QFileInfo(p.file).fileName()).arg(p.line).arg(p.column).arg(p.message));
                it->setForeground(p.severity == "error" ? QColor(239, 83, 80) : QColor(255, 193, 7));
                it->setData(Qt::UserRole, p.file);
                it->setData(Qt::UserRole + 1, p.line);
                it->setData(Qt::UserRole + 2, p.column);
                problems_->addItem(it);
            }
            status_->setText(r.ok ? QString("Built %1 in %2 ms%3 — hot-reloaded").arg(r.script_id).arg(r.millis).arg(r.cached ? " (cached)" : "")
                                  : QString("Build failed: %1 problem(s). The running version is unchanged.").arg(r.problems.size()));
        }
    }
}

void ScriptEditor::duplicate() {
    auto* e = current();
    if (!e) return;
    QString err;
    auto s = ctx_.scripts->duplicate(e->script_id, &err);
    if (!s) {
        QMessageBox::warning(this, "Duplicate", err);
        return;
    }
    if (ctx_.rebuild_script) ctx_.rebuild_script(s->id);
    open_script(s->id);
}

void ScriptEditor::new_indicator() {
    NewIndicatorDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    QString err;
    auto s = ctx_.scripts->create(d.name(), d.template_name(), &err);
    if (!s) {
        QMessageBox::warning(this, "New indicator", err);
        return;
    }
    open_script(s->id);
    if (ctx_.rebuild_script) ctx_.rebuild_script(s->id);
}

void ScriptEditor::find_next(bool backwards) {
    auto* e = current();
    if (!e || find_->text().isEmpty()) return;
    QTextDocument::FindFlags f;
    if (backwards) f |= QTextDocument::FindBackward;
    if (!e->find(find_->text(), f)) {
        QTextCursor c = e->textCursor();
        c.movePosition(backwards ? QTextCursor::End : QTextCursor::Start);
        e->setTextCursor(c);
        e->find(find_->text(), f);
    }
}

void ScriptEditor::replace_one() {
    auto* e = current();
    if (!e || e->isReadOnly()) return;
    if (e->textCursor().selectedText() == find_->text()) e->textCursor().insertText(replace_->text());
    find_next(false);
}

}  // namespace swa::ui
