// SPDX-License-Identifier: Apache-2.0
#include "scripting/scripting.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>

#include "base/base.hpp"
#include "store/stores.hpp"

#ifndef SWA_SDK_CXX_COMPILER
#define SWA_SDK_CXX_COMPILER ""
#endif
#ifndef SWA_SDK_C_COMPILER
#define SWA_SDK_C_COMPILER ""
#endif
#ifndef SWA_CMAKE_COMMAND
#define SWA_CMAKE_COMMAND ""
#endif
#ifndef SWA_NINJA_COMMAND
#define SWA_NINJA_COMMAND ""
#endif

namespace swa::scripting {

// ================================================================ registry
ScriptRegistry::ScriptRegistry(QString builtin_dir, QString user_dir, store::UserStore& user, QString templates_dir, QObject* parent)
    : QObject(parent), builtin_dir_(std::move(builtin_dir)), user_dir_(std::move(user_dir)), templates_dir_(std::move(templates_dir)), user_(user) {
    rescan();
}

std::optional<ScriptInfo> ScriptRegistry::read(const QString& dir, bool builtin) const {
    QFile f(dir + "/script.json");
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const auto o = QJsonDocument::fromJson(f.readAll()).object();
    ScriptInfo s;
    s.id = o["id"].toString();
    s.name = o["name"].toString(s.id);
    s.version = o["version"].toInt(1);
    s.target = o["target"].toString(QFileInfo(dir).fileName());
    s.dir = QDir(dir).absolutePath();
    s.builtin = builtin;
    if (s.id.isEmpty() || !QFileInfo::exists(s.dir + "/CMakeLists.txt")) return std::nullopt;
    return s;
}

void ScriptRegistry::rescan() {
    scripts_.clear();
    for (const auto& base : {builtin_dir_, user_dir_}) {
        const bool builtin = base == builtin_dir_;
        QDir d(base);
        for (const auto& sub : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            if (auto s = read(d.filePath(sub), builtin)) scripts_.push_back(*s);
    }
    Q_EMIT changed();
}

std::optional<ScriptInfo> ScriptRegistry::find(const QString& id) const {
    for (const auto& s : scripts_)
        if (s.id == id) return s;
    return std::nullopt;
}

QString ScriptRegistry::slug(const QString& name) {
    QString s = name.toLower();
    s.replace(QRegularExpression("[^a-z0-9]+"), "_");
    s.remove(QRegularExpression("^_+|_+$"));
    if (s.isEmpty()) s = "indicator";
    if (s[0].isDigit()) s.prepend("i_");
    return s;
}

namespace {
bool copy_dir(const QString& from, const QString& to) {
    QDir().mkpath(to);
    QDir src(from);
    for (const auto& f : src.entryList(QDir::Files)) {
        QFile::remove(to + "/" + f);
        if (!QFile::copy(src.filePath(f), to + "/" + f)) return false;
        QFile::setPermissions(to + "/" + f, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser);
    }
    return true;
}

QString read_text(const QString& p) {
    QFile f(p);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

bool write_text(const QString& p, const QString& s) {
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(s.toUtf8());
    return true;
}

QString class_name(const QString& slug) {
    QString out;
    bool up = true;
    for (QChar c : slug) {
        if (c == '_') {
            up = true;
            continue;
        }
        out += up ? c.toUpper() : c;
        up = false;
    }
    return out + "Study";
}

QString cmake_for(const QString& target) {
    return QString(R"(# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.24)
project(%1 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(TradingFramework CONFIG REQUIRED)
if(NOT SWA_PLUGIN_TARGET)
  set(SWA_PLUGIN_TARGET %1)
endif()
ntf_add_study_plugin(${SWA_PLUGIN_TARGET} SOURCES plugin.cpp study.hpp INDICATOR_PROFILE)
)").arg(target);
}
}  // namespace

std::optional<ScriptInfo> ScriptRegistry::create(const QString& name, const QString& template_name, QString* error) {
    const QString base = slug(name);
    QString target = "user_" + base;
    QString dir = user_dir_ + "/" + target;
    for (int k = 2; QFileInfo::exists(dir); ++k) {
        target = "user_" + base + "_" + QString::number(k);
        dir = user_dir_ + "/" + target;
    }
    const QString id = "user." + target.mid(5);
    const QString cls = class_name(target.mid(5));
    QString tpl = read_text(templates_dir_ + "/" + template_name + ".hpp");
    if (tpl.isEmpty()) {
        if (error) *error = "template not found: " + template_name;
        return std::nullopt;
    }
    tpl.replace("@CLASS@", cls).replace("@ID@", id).replace("@NAME@", name);
    QDir().mkpath(dir);
    const QString plugin = QString("// SPDX-License-Identifier: Apache-2.0\n#include \"study.hpp\"\n\n#include <trading/plugin/export.hpp>\n\nTRADING_EXPORT_PLUGIN(%1)\n").arg(cls);
    QJsonObject meta{{"id", id}, {"version", 1}, {"name", name}, {"profile", "indicator"}, {"builtin", false},
                     {"target", target}, {"created", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                     {"swa_profile_version", 1}};
    if (!write_text(dir + "/study.hpp", tpl) || !write_text(dir + "/plugin.cpp", plugin) || !write_text(dir + "/CMakeLists.txt", cmake_for(target)) ||
        !write_text(dir + "/script.json", QString::fromUtf8(QJsonDocument(meta).toJson()))) {
        if (error) *error = "cannot write the script files in " + dir;
        return std::nullopt;
    }
    user_.register_script(id, dir);
    rescan();
    return find(id);
}

std::optional<ScriptInfo> ScriptRegistry::duplicate(const QString& id, QString* error) {
    auto src = find(id);
    if (!src) {
        if (error) *error = "unknown script " + id;
        return std::nullopt;
    }
    const QString base = slug(src->name) + "_copy";
    QString target = "user_" + base;
    QString dir = user_dir_ + "/" + target;
    for (int k = 2; QFileInfo::exists(dir); ++k) {
        target = "user_" + base + "_" + QString::number(k);
        dir = user_dir_ + "/" + target;
    }
    if (!copy_dir(src->dir, dir)) {
        if (error) *error = "cannot copy the script";
        return std::nullopt;
    }
    const QString new_id = "user." + target.mid(5);
    QString study = read_text(dir + "/study.hpp");
    study.replace("\"" + src->id + "\"", "\"" + new_id + "\"");
    write_text(dir + "/study.hpp", study);
    write_text(dir + "/CMakeLists.txt", cmake_for(target));
    QJsonObject meta{{"id", new_id}, {"version", 1}, {"name", src->name + " (copy)"}, {"profile", "indicator"}, {"builtin", false},
                     {"target", target}, {"copied_from", src->id}, {"created", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    write_text(dir + "/script.json", QString::fromUtf8(QJsonDocument(meta).toJson()));
    user_.register_script(new_id, dir);
    rescan();
    return find(new_id);
}

bool ScriptRegistry::remove(const QString& id) {
    auto s = find(id);
    if (!s || s->builtin) return false;
    QDir(s->dir).removeRecursively();
    user_.unregister_script(id);
    rescan();
    return true;
}

// ================================================================ toolchain
QString Toolchain::describe() const {
    if (!valid()) return "No C++ toolchain found";
    return QString("%1 (%2), CMake %3, Ninja %4").arg(QFileInfo(cxx).fileName(), kind, cmake, ninja);
}

#ifdef _WIN32
namespace {
// cl.exe only works with the environment vcvars64.bat sets (INCLUDE, LIB, the SDK tools on PATH).
// When the app was started without it, run the vcvars64.bat of the same Visual Studio install and
// toolset version as cl.exe (…/VC/Tools/MSVC/<ver>/bin/Hostx64/x64/cl.exe) and keep what it sets.
QHash<QString, QString> msvc_environment(const QString& cl) {
    QHash<QString, QString> out;
    if (qEnvironmentVariableIsSet("INCLUDE") && qEnvironmentVariableIsSet("LIB")) return out;  // Developer prompt
    QDir d = QFileInfo(cl).absoluteDir();  // x64
    for (int i = 0; i < 3; ++i) d.cdUp();  // bin/Hostx64/x64 -> <ver>
    const QString ver = d.dirName();
    for (int i = 0; i < 3; ++i) d.cdUp();  // <ver> -> MSVC -> Tools -> VC
    const QString vcvars = d.filePath("Auxiliary/Build/vcvars64.bat");
    if (!QFileInfo::exists(vcvars)) {
        qWarning().noquote() << "MSVC: vcvars64.bat not found next to" << cl;
        return out;
    }
    QElapsedTimer timer;
    timer.start();
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    // `call` keeps cmd running after the batch file; `set` then prints the resulting environment.
    p.setNativeArguments(QString("/d /s /c \"call \"%1\" -vcvars_ver=%2 >nul 2>&1 && set\"")
                             .arg(QDir::toNativeSeparators(vcvars), ver));
    p.start("cmd.exe", {});
    if (!p.waitForFinished(60000) || p.exitCode() != 0) {
        qWarning().noquote() << "MSVC: running vcvars64.bat failed for toolset" << ver;
        return out;
    }
    const QProcessEnvironment base = QProcessEnvironment::systemEnvironment();
    for (const QString& line : QString::fromLocal8Bit(p.readAllStandardOutput()).split("\r\n", Qt::SkipEmptyParts)) {
        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        const QString key = line.left(eq), value = line.mid(eq + 1);
        if (base.value(key) != value) out.insert(key, value);
    }
    if (!out.contains("INCLUDE")) {
        qWarning().noquote() << "MSVC: vcvars64.bat set no INCLUDE for toolset" << ver;
        out.clear();
        return out;
    }
    qInfo().noquote() << "MSVC: loaded the environment of toolset" << ver << "in" << timer.elapsed() << "ms";
    return out;
}
}  // namespace
#endif

QStringList ToolchainLocator::extra_tool_dirs() {
#if defined(__APPLE__)
    return {"/opt/homebrew/bin", "/usr/local/bin", "/opt/local/bin", "/usr/bin",
            "/Library/Developer/CommandLineTools/usr/bin", "/Applications/Xcode.app/Contents/Developer/usr/bin"};
#elif defined(_WIN32)
    return {};
#else
    return {"/usr/local/bin", "/usr/bin", "/snap/bin", QDir::homePath() + "/.local/bin"};
#endif
}

Toolchain ToolchainLocator::detect(const QString& cmake_o, const QString& ninja_o, const QString& cxx_o) {
    Toolchain t;
    auto pick = [](const QString& override_path, const QString& recorded, const QStringList& names) -> QString {
        if (!override_path.isEmpty() && QFileInfo::exists(override_path)) return override_path;
        if (!recorded.isEmpty() && QFileInfo::exists(recorded)) return recorded;
        for (const auto& n : names) {
            const QString p = QStandardPaths::findExecutable(n);
            if (!p.isEmpty()) return p;
        }
        // An app started from Finder (or a desktop launcher) doesn't get the shell's PATH: look where
        // Homebrew, MacPorts and the system install the tools too.
        const QStringList extra = extra_tool_dirs();
        for (const auto& n : names) {
            const QString p = QStandardPaths::findExecutable(n, extra);
            if (!p.isEmpty()) return p;
        }
        return {};
    };
    t.cmake = pick(cmake_o, SWA_CMAKE_COMMAND, {"cmake"});
    t.ninja = pick(ninja_o, SWA_NINJA_COMMAND, {"ninja"});
    t.cxx = pick(cxx_o, SWA_SDK_CXX_COMPILER, {"g++", "clang++", "cl"});
    t.c = QString(SWA_SDK_C_COMPILER);
    if (!t.c.isEmpty() && !QFileInfo::exists(t.c)) t.c.clear();
    const QString n = QFileInfo(t.cxx).fileName().toLower();
    t.kind = n.contains("clang") ? "clang" : n.startsWith("cl") && n.endsWith(".exe") && n.size() <= 6 ? "msvc" : "gcc";
    t.bin_dir = QFileInfo(t.cxx).absolutePath();
#ifdef _WIN32
    if (t.kind == "msvc") t.env = msvc_environment(t.cxx);
#endif
    return t;
}

QVector<Problem> parse_compiler_output(const QString& text) {
    QVector<Problem> out;
    static const QRegularExpression gcc(R"(^(.*?):(\d+):(\d+):\s+(fatal error|error|warning|note):\s+(.*)$)");
    static const QRegularExpression msvc(R"(^(.*?)\((\d+)(?:,(\d+))?\)\s*:\s+(fatal error|error|warning)\s+[A-Z]+\d+:\s+(.*)$)");
    static const QRegularExpression cmake_err(R"(^CMake Error at (.*?):(\d+))");
    for (const auto& raw : text.split('\n')) {
        const QString line = raw.trimmed();
        QRegularExpressionMatch m = gcc.match(line);
        if (!m.hasMatch()) m = msvc.match(line);
        if (m.hasMatch()) {
            Problem p;
            p.file = m.captured(1);
            p.line = m.captured(2).toInt();
            p.column = m.captured(3).toInt();
            p.severity = m.captured(4).contains("error") ? "error" : m.captured(4);
            p.message = m.captured(5);
            out.push_back(p);
            continue;
        }
        m = cmake_err.match(line);
        if (m.hasMatch()) out.push_back({m.captured(1), m.captured(2).toInt(), 0, "error", line});
    }
    return out;
}

// ================================================================ build service
BuildService::BuildService(QString sdk_dir, QString builds_dir, QObject* parent)
    : QObject(parent), sdk_(std::move(sdk_dir)), builds_(std::move(builds_dir)) {
    qRegisterMetaType<swa::scripting::BuildResult>("swa::scripting::BuildResult");
}

QString BuildService::source_hash(const ScriptInfo& s) const {
    QCryptographicHash h(QCryptographicHash::Sha256);
    QDir d(s.dir);
    for (const auto& f : d.entryList(QDir::Files, QDir::Name)) {
        QFile file(d.filePath(f));
        if (file.open(QIODevice::ReadOnly)) {
            h.addData(f.toUtf8());
            h.addData(file.readAll());
        }
    }
    // The SDK library and headers are part of the build identity.
    for (const QString& f : {sdk_ + "/lib/cmake/TradingFramework/TradingFrameworkTargets.cmake",
                             sdk_ + "/lib/cmake/TradingFramework/TradingFrameworkConfig.cmake"}) {
        QFile file(f);
        if (file.open(QIODevice::ReadOnly)) h.addData(file.readAll());
    }
    // Every SDK header and library file: a framework change (for example a new bar flag in the
    // plugin interface) rebuilds every script. The CMake files name the library relative to the SDK
    // (${_IMPORT_PREFIX}), so the files are read here directly.
    for (const QString& sub : {QString("/include"), QString("/lib")}) {
        QStringList files;
        QDirIterator it(sdk_ + sub, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) files << it.next();
        files.sort();
        for (const QString& f : files) {
            h.addData(f.mid(sdk_.size()).toUtf8());
            if (sub == "/include") {
                QFile file(f);
                if (file.open(QIODevice::ReadOnly)) h.addData(file.readAll());
            } else {
                const QFileInfo fi(f);
                h.addData(QByteArray::number(fi.size()) + QByteArray::number(fi.lastModified().toMSecsSinceEpoch()));
            }
        }
    }
    h.addData(tc_.cxx.toUtf8());
    return QString::fromLatin1(h.result().toHex().left(16));
}

std::optional<QString> BuildService::cached_module(const ScriptInfo& s) const {
    const QString dir = builds_ + "/" + s.target + "/" + source_hash(s);
    const QString dll = dir + "/" + s.target + ".ntfplugin" +
#ifdef _WIN32
                        ".dll";
#elif defined(__APPLE__)
                        ".so";
#else
                        ".so";
#endif
    if (QFileInfo::exists(dll)) return dll;
    return std::nullopt;
}

std::optional<QString> BuildService::prebuilt_module(const ScriptInfo& s) const {
    if (!s.builtin || prebuilt_.isEmpty()) return std::nullopt;
    const QString dll = prebuilt_ + "/" + s.target + ".ntfplugin" +
#ifdef _WIN32
                        ".dll";
#else
                        ".so";
#endif
    if (QFileInfo::exists(dll)) return dll;
    return std::nullopt;
}

bool BuildService::busy(const QString& id) const { return active_.contains(id); }

void BuildService::build(const ScriptInfo& script, bool force) {
    if (active_.contains(script.id)) {
        // Coalesce: rebuild once the current build finishes.
        for (const auto& q : queue_)
            if (q.first.id == script.id) return;
    }
    queue_.enqueue({script, force});
    pump();
}

void BuildService::pump() {
    while (running_ < parallel_ && !queue_.isEmpty()) {
        int idx = -1;
        for (int i = 0; i < queue_.size(); ++i)
            if (!active_.contains(queue_[i].first.id)) {
                idx = i;
                break;
            }
        if (idx < 0) return;
        auto item = queue_.takeAt(idx);
        run(item.first, item.second);
    }
}

void BuildService::run(const ScriptInfo& s, bool force) {
    if (!force) {
        if (auto dll = cached_module(s)) {
            BuildResult r;
            r.script_id = s.id;
            r.ok = true;
            r.cached = true;
            r.module_path = *dll;
            Q_EMIT finished(r);
            return;
        }
    }
    BuildResult* res = new BuildResult();
    res->script_id = s.id;
    if (!tc_.valid()) {
        // Built-in indicators ship prebuilt (from the same sources, through the same SDK and
        // plugin helper), so a PC without a compiler still has them; user scripts need a toolchain.
        if (auto dll = prebuilt_module(s)) {
            res->ok = true;
            res->cached = true;
            res->module_path = *dll;
            res->log = "No C++ toolchain on this PC: using the module shipped with the app.";
            Q_EMIT finished(*res);
            delete res;
            return;
        }
        res->log ="No C++ toolchain was found. Install a C++20 compiler (GCC 13+, Clang 16+ or MSVC 2022) plus CMake and Ninja, "
                   "or set their paths in Settings > Indicators.";
        res->problems.push_back({s.source(), 0, 0, "error", res->log});
        Q_EMIT finished(*res);
        delete res;
        return;
    }
    const QString hash = source_hash(s);
    const QString dir = builds_ + "/" + s.target + "/" + hash;
    QDir().mkpath(dir);
    active_.insert(s.id);
    ++running_;
    Q_EMIT started(s.id);
    auto* timer = new QElapsedTimer();
    timer->start();
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (auto it = tc_.env.cbegin(); it != tc_.env.cend(); ++it) env.insert(it.key(), it.value());
    QString path = QDir::toNativeSeparators(tc_.bin_dir) + QDir::listSeparator() + env.value("PATH");
    // Finder-launched apps get a minimal PATH; the tools CMake runs (ninja, the compiler, xcrun) live
    // in these directories.
    for (const auto& d : ToolchainLocator::extra_tool_dirs())
        if (!path.split(QDir::listSeparator()).contains(d)) path += QDir::listSeparator() + d;
    env.insert("PATH", path);
    QStringList configure = {"-S", s.dir, "-B", dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                             "-DCMAKE_PREFIX_PATH=" + sdk_, "-DCMAKE_CXX_COMPILER=" + tc_.cxx, "-DCMAKE_MAKE_PROGRAM=" + tc_.ninja,
                             "-DSWA_PLUGIN_TARGET=" + s.target};
    if (!tc_.c.isEmpty()) configure << "-DCMAKE_C_COMPILER=" + tc_.c;
    auto* proc = new QProcess(this);
    proc->setProcessEnvironment(env);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    auto stage = std::make_shared<int>(0);
    auto finish = [this, s, res, proc, timer, dir](bool ok) {
        res->ok = ok;
        res->millis = timer->elapsed();
        res->problems = parse_compiler_output(res->log);
        if (ok) {
            const QString dll = dir + "/" + s.target + ".ntfplugin" +
#ifdef _WIN32
                                ".dll";
#else
                                ".so";
#endif
            res->ok = QFileInfo::exists(dll);
            res->module_path = dll;
        }
        if (!res->ok && res->problems.isEmpty()) res->problems.push_back({s.source(), 0, 0, "error", "build failed: see the build log"});
        // A built-in indicator that fails to build here (e.g. a broken or incomplete toolchain) loads the
        // module shipped with the app, as on a PC without a toolchain; the log keeps the failure.
        if (!res->ok) {
            if (auto shipped = prebuilt_module(s)) {
                qWarning().noquote() << "indicator build failed; using the shipped module:" << s.id;
                res->log += "\nThe build failed on this PC: using the module shipped with the app.\n";
                res->ok = true;
                res->cached = true;
                res->module_path = *shipped;
                res->problems.clear();
            }
        }
        active_.remove(s.id);
        --running_;
        Q_EMIT finished(*res);
        delete res;
        delete timer;
        proc->deleteLater();
        pump();
    };
    connect(proc, &QProcess::readyRead, this, [this, proc, res, s] {
        const QString t = QString::fromLocal8Bit(proc->readAll());
        res->log += t;
        Q_EMIT output(s.id, t);
    });
    connect(proc, &QProcess::finished, this, [this, proc, stage, finish, dir](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0) {
            finish(false);
            return;
        }
        if (*stage == 0) {
            *stage = 1;
            proc->start(tc_.cmake, {"--build", dir});
            return;
        }
        finish(true);
    });
    connect(proc, &QProcess::errorOccurred, this, [res, proc](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) res->log += "\nfailed to start: " + proc->program() + "\n";
    });
    res->log += "> cmake " + configure.join(' ') + "\n";
    proc->start(tc_.cmake, configure);
}

// ================================================================ plugin manager
PluginManager::PluginManager(store::UserStore& user, QString cache_dir, QStringList trusted_dirs, QObject* parent)
    : QObject(parent), user_(user), cache_(std::move(cache_dir)), trusted_dirs_(std::move(trusted_dirs)) {
    for (auto& d : trusted_dirs_) d = QDir(d).absolutePath();
}

bool PluginManager::downloaded_marker(const QString& path) {
#ifdef _WIN32
    QFile ads(path + ":Zone.Identifier");
    if (!ads.open(QIODevice::ReadOnly)) return false;
    static const QRegularExpression zone(R"(ZoneId\s*=\s*(\d+))");
    auto m = zone.match(QString::fromLatin1(ads.readAll()));
    return m.hasMatch() && m.captured(1).toInt() >= 3;
#else
    Q_UNUSED(path);
    return false;
#endif
}

TrustResult PluginManager::evaluate(const QString& path) const {
    TrustResult r;
    const QString abs = QFileInfo(path).absoluteFilePath();
    r.sha256 = base::sha256_file(abs);
    if (r.sha256.isEmpty()) {
        r.reason = "the module cannot be read";
        return r;
    }
    if (!app_dir_.isEmpty() && abs.startsWith(app_dir_ + "/", Qt::CaseInsensitive)) {
        r.trusted = true;
        r.reason = "shipped with the app";
        return r;
    }
    if (downloaded_marker(abs)) {
        r.reason = "the file carries a downloaded-file marker (Zone.Identifier). Remove it in the file's Properties "
                   "dialog (Unblock) only if you trust the file";
        return r;
    }
    for (const auto& d : trusted_dirs_)
        if (abs.startsWith(d + "/", Qt::CaseInsensitive)) {
            r.trusted = true;
            r.reason = "trusted development directory";
            return r;
        }
    if (user_.is_trusted(abs, r.sha256)) {
        r.trusted = true;
        r.reason = "approved by the user";
        return r;
    }
    r.needs_confirmation = true;
    r.reason = "not approved yet";
    return r;
}

void PluginManager::approve(const QString& path, const QString& sha256) { user_.trust(QFileInfo(path).absoluteFilePath(), sha256); }

bool PluginManager::load(const QString& id, const QString& path, QString* error) {
    const TrustResult t = evaluate(path);
    if (!t.trusted) {
        if (error) *error = "Plugin not loaded: " + t.reason;
        return false;
    }
    // Shadow copy so the original can be rebuilt while it is loaded (NTF §14.6 item 4).
    const QString dir = cache_ + "/" + t.sha256;
    QDir().mkpath(dir);
    const QString copy = dir + "/" + QFileInfo(path).fileName();
    if (!QFileInfo::exists(copy) && !QFile::copy(path, copy)) {
        if (error) *error = "cannot create the shadow copy " + copy;
        return false;
    }
    auto m = trading::plugin::PluginModule::load(copy.toStdString(), trading::plugin::TrustDecision{true, t.reason.toStdString()});
    if (!m) {
        if (error) *error = QString::fromStdString(m.error().describe());
        return false;
    }
    if (QString::fromUtf8(m.value().name().data(), static_cast<int>(m.value().name().size())) != id)
        qWarning() << "plugin" << path << "declares id" << QString::fromStdString(std::string(m.value().name())) << "expected" << id;
    const bool reloaded = modules_.contains(id);
    // Studies created from the previous module keep it alive until they are destroyed.
    modules_[id] = m.value();
    paths_[id] = path;
    Q_EMIT loaded_module(id, reloaded);
    return true;
}

std::optional<trading::plugin::PluginModule> PluginManager::module(const QString& id) const {
    auto it = modules_.find(id);
    if (it == modules_.end()) return std::nullopt;
    return *it;
}

}  // namespace swa::scripting
