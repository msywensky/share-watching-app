// SPDX-License-Identifier: Apache-2.0
// swa_scripting: script registry, toolchain detection, build service and plugin manager
// (design §13.7). The built-in indicators are ordinary scripts built and loaded by this pipe.
#pragma once

#include <QDir>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include <trading/plugin/host.hpp>

namespace swa::store {
class UserStore;
}

namespace swa::scripting {

struct ScriptInfo {
    QString id;       // e.g. "swa.sma" or "user.my_indicator"
    QString name;
    int version{1};
    QString dir;      // source directory
    QString target;   // CMake target / module base name
    bool builtin{false};
    QString source() const { return dir + "/study.hpp"; }
};

class ScriptRegistry : public QObject {
    Q_OBJECT
public:
    ScriptRegistry(QString builtin_dir, QString user_dir, store::UserStore& user, QString templates_dir, QObject* parent = nullptr);
    void rescan();
    QVector<ScriptInfo> scripts() const { return scripts_; }
    std::optional<ScriptInfo> find(const QString& id) const;
    // New user script from a template: "blank", "overlay", "oscillator". Returns its id.
    std::optional<ScriptInfo> create(const QString& name, const QString& template_name, QString* error);
    // Copies a built-in into the user scripts directory with a new id.
    std::optional<ScriptInfo> duplicate(const QString& id, QString* error);
    bool remove(const QString& id);
    static QString slug(const QString& name);

Q_SIGNALS:
    void changed();

private:
    std::optional<ScriptInfo> read(const QString& dir, bool builtin) const;
    QString builtin_dir_, user_dir_, templates_dir_;
    store::UserStore& user_;
    QVector<ScriptInfo> scripts_;
};

struct Toolchain {
    QString cmake, ninja, cxx, c;
    QString kind;  // gcc | clang | msvc
    QString bin_dir;
    // Extra environment for build processes. MSVC: what vcvars64.bat sets (INCLUDE, LIB, PATH, ...)
    // when the app was not started from a Developer prompt; empty otherwise.
    QHash<QString, QString> env;
    bool valid() const { return !cmake.isEmpty() && !ninja.isEmpty() && !cxx.isEmpty(); }
    QString describe() const;
};

class ToolchainLocator {
public:
    // Order: explicit overrides, the toolchain the SDK was built with, then PATH, then the usual
    // install directories (extra_tool_dirs: an app started from Finder doesn't get the shell's PATH).
    static Toolchain detect(const QString& cmake_override = {}, const QString& ninja_override = {}, const QString& cxx_override = {});
    static QStringList extra_tool_dirs();  // /opt/homebrew/bin, /usr/local/bin, ... (none on Windows)
};

struct Problem {
    QString file;
    int line{0}, column{0};
    QString severity;  // error | warning | note
    QString message;
};
// GCC/Clang `file:line:col: error: msg` and MSVC `file(line,col): error C1234: msg`.
QVector<Problem> parse_compiler_output(const QString& text);

struct BuildResult {
    QString script_id;
    bool ok{false};
    bool cached{false};
    QString module_path;
    QVector<Problem> problems;
    QString log;
    qint64 millis{0};
};

class BuildService : public QObject {
    Q_OBJECT
public:
    BuildService(QString sdk_dir, QString builds_dir, QObject* parent = nullptr);
    void set_toolchain(const Toolchain& t) { tc_ = t; }
    const Toolchain& toolchain() const { return tc_; }
    void set_parallel(int n) { parallel_ = std::max(1, n); }
    // Modules of the built-in indicators shipped with the app (<bin>/share/swa/plugins). When this
    // PC has no C++ toolchain, a built-in script uses its shipped module instead of failing.
    void set_prebuilt_dir(const QString& dir) { prebuilt_ = dir; }
    std::optional<QString> prebuilt_module(const ScriptInfo& s) const;
    // Queues a build; a cached module with the same source hash is reused unless forced.
    void build(const ScriptInfo& script, bool force = false);
    bool busy(const QString& id) const;
    int pending() const { return queue_.size() + running_; }
    QString source_hash(const ScriptInfo& s) const;
    std::optional<QString> cached_module(const ScriptInfo& s) const;

Q_SIGNALS:
    void started(QString id);
    void output(QString id, QString text);
    void finished(swa::scripting::BuildResult result);

private:
    void pump();
    void run(const ScriptInfo& s, bool force);
    QString sdk_, builds_, prebuilt_;
    Toolchain tc_;
    QQueue<QPair<ScriptInfo, bool>> queue_;
    QSet<QString> active_;
    int running_{0};
    int parallel_{2};
};

struct TrustResult {
    bool trusted{false};
    bool needs_confirmation{false};
    QString reason;
    QString sha256;
};

class PluginManager : public QObject {
    Q_OBJECT
public:
    PluginManager(store::UserStore& user, QString cache_dir, QStringList trusted_dirs, QObject* parent = nullptr);
    // Modules shipped inside the app's own folder are part of the app, like its DLLs: trusted even
    // when the folder was downloaded and carries the downloaded-file marker.
    void set_app_modules_dir(const QString& dir) { app_dir_ = QDir(dir).absolutePath(); }
    // Trust gate (NTF §14.5): downloaded files refused; trusted development directories load
    // without a prompt; anything else needs an explicit approval stored per (path, SHA-256).
    TrustResult evaluate(const QString& path) const;
    void approve(const QString& path, const QString& sha256);
    // Loads (or reloads) the module for a script id from `path` via a shadow copy.
    bool load(const QString& id, const QString& path, QString* error);
    std::optional<trading::plugin::PluginModule> module(const QString& id) const;
    QStringList loaded() const { return modules_.keys(); }
    QString path_of(const QString& id) const { return paths_.value(id); }
    static bool downloaded_marker(const QString& path);

Q_SIGNALS:
    void loaded_module(QString id, bool reloaded);

private:
    store::UserStore& user_;
    QString cache_;
    QString app_dir_;
    QStringList trusted_dirs_;
    QHash<QString, trading::plugin::PluginModule> modules_;
    QHash<QString, QString> paths_;
};

}  // namespace swa::scripting

Q_DECLARE_METATYPE(swa::scripting::BuildResult)
