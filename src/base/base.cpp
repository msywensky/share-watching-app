// SPDX-License-Identifier: Apache-2.0
#include "base/base.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QEventLoop>
#include <algorithm>
#include <memory>
#include <string>
#include <QTimer>
#include <QDebug>

#ifdef SWA_HAVE_QTKEYCHAIN
#include <qtkeychain/keychain.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincred.h>
#endif

namespace swa::base {

namespace {
QMutex g_log_mutex;
QString g_log_path;
QFile* g_log_file = nullptr;
constexpr qint64 kMaxLogBytes = 10LL * 1024 * 1024;
constexpr int kLogFiles = 5;

void rotate() {
    if (!g_log_file) return;
    g_log_file->close();
    for (int i = kLogFiles - 1; i >= 1; --i) {
        const QString from = i == 1 ? g_log_path : g_log_path + "." + QString::number(i - 1);
        const QString to = g_log_path + "." + QString::number(i);
        QFile::remove(to);
        QFile::rename(from, to);
    }
    g_log_file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
}

void handler(QtMsgType type, const QMessageLogContext&, const QString& msg) {
    const char* lvl = "INFO";
    switch (type) {
        case QtDebugMsg: lvl = "DEBUG"; break;
        case QtInfoMsg: lvl = "INFO"; break;
        case QtWarningMsg: lvl = "WARN"; break;
        case QtCriticalMsg: lvl = "ERROR"; break;
        case QtFatalMsg: lvl = "FATAL"; break;
    }
    const QString line = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs) + " " + lvl + " " + redact(msg);
    QMutexLocker lock(&g_log_mutex);
    if (g_log_file && g_log_file->isOpen()) {
        if (g_log_file->size() > kMaxLogBytes) rotate();
        QTextStream ts(g_log_file);
        ts << line << '\n';
        ts.flush();
    }
    write_stderr(line);
    if (type == QtFatalMsg) abort();
}

QString g_data_dir;
QString g_logs_dir;
QMutex g_secret_mutex;
QStringList g_secrets;  // values masked wherever they appear in a log line (the API key)

// True when files can be created in the directory (a bin folder under Program Files may be read-only).
bool writable_dir(const QString& dir) {
    if (!QDir().mkpath(dir)) return false;
    QFile probe(dir + "/.write-test");
    if (!probe.open(QIODevice::WriteOnly)) return false;
    probe.close();
    probe.remove();
    return true;
}
}  // namespace

void add_secret(const QString& secret) {
    const QString s = secret.trimmed();
    if (s.size() < 6) return;  // too short to mask without mangling ordinary words
    QMutexLocker lock(&g_secret_mutex);
    if (!g_secrets.contains(s)) g_secrets << s;
}

QString redact(const QString& text) {
    static const QRegularExpression token(R"((api_token=)[^&\s"']+)");
    static const QRegularExpression bearer(R"((Authorization:\s*Bearer\s+)\S+)", QRegularExpression::CaseInsensitiveOption);
    QString s = text;
    s.replace(token, "\\1<redacted>");
    s.replace(bearer, "\\1<redacted>");
    // Alpaca credentials travel as headers, and as JSON keys in the stream auth message.
    static const QRegularExpression apca(R"re((APCA-API-(?:KEY-ID|SECRET-KEY)\s*[:=]\s*)[^\s,;&"']+)re",
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression apca_json(R"re(("(?:key|secret)"\s*:\s*")[^"]*)re");
    s.replace(apca, "\\1<redacted>");
    s.replace(apca_json, "\\1<redacted>");
    QMutexLocker lock(&g_secret_mutex);
    for (const QString& secret : g_secrets) s.replace(secret, "<redacted>");
    return s;
}

void write_stderr(const QString& line) {
#ifdef _WIN32
    HANDLE console = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;
    if (console && console != INVALID_HANDLE_VALUE && GetConsoleMode(console, &mode)) {
        const std::wstring text = (line + "\r\n").toStdWString();
        size_t done = 0;
        while (done < text.size()) {
            DWORD n = 0;
            const auto part = static_cast<DWORD>(std::min<size_t>(text.size() - done, 8000));  // older consoles cap one write
            if (!WriteConsoleW(console, text.data() + done, part, &n, nullptr) || n == 0) break;
            done += n;
        }
        if (done > 0) return;
    }
#endif
    fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
}

QString mask_account(const QString& account) {
    const QString a = account.trimmed();
    if (a.isEmpty()) return {};
    const QString dots = QString::fromUtf8("\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2");  // •••
    if (a.size() <= 5) return dots + a.right(1);
    return a.left(2) + dots + a.right(3);
}

void init_logging(const QString& directory) {
    QDir().mkpath(directory);
    QMutexLocker lock(&g_log_mutex);
    g_log_path = directory + "/swa.log";
    g_log_file = new QFile(g_log_path);
    g_log_file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
    qInstallMessageHandler(handler);
}

QString log_file_path() { return g_log_path; }

void Paths::init(const QString& data_dir_override) {
    g_data_dir = data_dir_override.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                             : data_dir_override;
    // Logs go beside the executable (<bin>/logs) so they travel with a copied bin folder and are
    // easy to find; if that folder is read-only they go to the data directory instead. Inside a
    // macOS .app they always go to the data directory: writing into the bundle breaks its signature.
    const QString bin_logs = QCoreApplication::applicationDirPath() + "/logs";
    const bool in_app_bundle = QCoreApplication::applicationDirPath().endsWith(".app/Contents/MacOS");
    g_logs_dir = !in_app_bundle && writable_dir(bin_logs) ? bin_logs : g_data_dir + "/logs";
    for (const QString& d : {g_data_dir, scripts_dir(), builds_dir(), plugin_cache_dir(), logs_dir()}) QDir().mkpath(d);
}

QString Paths::data_dir() { return g_data_dir; }
QString Paths::scripts_dir() { return g_data_dir + "/scripts"; }
QString Paths::builds_dir() { return g_data_dir + "/builds"; }
QString Paths::plugin_cache_dir() { return g_data_dir + "/plugin-cache"; }
QString Paths::logs_dir() { return g_logs_dir.isEmpty() ? g_data_dir + "/logs" : g_logs_dir; }

// Everything the app reads besides the user's data lives next to the executable, so the bin
// directory can be copied to another machine and run as it is:
//   <bin>/share/swa/{tzdata, aliases.json, indicators, templates, plugins}   and   <bin>/sdk
// The build fills these in after linking. A `cmake --install` layout (<prefix>/bin beside
// <prefix>/share/swa and <prefix>/sdk) is accepted too, as is a macOS .app, which keeps both trees
// in Contents/Resources (packaging/macos). The source tree is never consulted.
namespace {
QString first_existing(const QStringList& candidates, const QString& marker) {
    for (const QString& c : candidates)
        if (QFileInfo::exists(c + marker)) return QDir(c).canonicalPath();
    return QDir::cleanPath(candidates.front());  // missing: callers report this path
}
QString app_dir() { return QCoreApplication::applicationDirPath(); }
QStringList beside_app(const QString& sub) {
    return {app_dir() + "/" + sub, app_dir() + "/../" + sub, app_dir() + "/../Resources/" + sub};
}
}  // namespace

QString Paths::resources_dir() {
    return first_existing(beside_app("share/swa"), "/tzdata/America/New_York");
}

QString Paths::tzdata_dir() { return resources_dir() + "/tzdata"; }

QString Paths::builtin_indicators_dir() {
    return first_existing(beside_app("share/swa/indicators"), "/swa_ma/study.hpp");
}

QString Paths::prebuilt_plugins_dir() {
    return first_existing(beside_app("share/swa/plugins"), "");
}

QString Paths::sdk_dir() {
    return first_existing(beside_app("sdk"), "/lib/cmake/TradingFramework/TradingFrameworkConfig.cmake");
}

QString Paths::templates_dir() {
    return first_existing(beside_app("share/swa/templates"), "");
}

// ---------------------------------------------------------------- secrets
namespace {
QHash<QString, QString> g_session_secrets;
QHash<QString, QString> g_env_names = {{"broker_alpaca_key_id", "APCA_API_KEY_ID"},
                                       {"broker_alpaca_secret", "APCA_API_SECRET_KEY"}};
bool g_keychain_failed = false;  // QtKeychain found no running backend (e.g. no Secret Service)
bool g_session_only = false;     // tests: never touch the OS keychain
QString target(const QString& name) { return "ShareWatchingApp/" + name; }

#ifdef SWA_HAVE_QTKEYCHAIN
// Secrets read from or written to the keychain, so each item is asked for once per run: macOS may
// prompt on every read. A change made to the keychain outside the app is seen after a restart.
QHash<QString, QString> g_keychain_cache;

// QtKeychain jobs are asynchronous; secrets are read rarely (start-up, settings), so each call
// waits for its job in a local event loop, at most kKeychainWaitMs (a keychain that waits for an
// approval nobody can give, e.g. on a headless machine, must not hang the app). The job deletes
// itself when it finishes, even after a time-out.
constexpr int kKeychainWaitMs = 15000;
struct JobResult {
    bool done{false};
    QKeychain::Error error{QKeychain::OtherError};
    QString text, message;
};
JobResult run_job(QKeychain::Job* job) {
    auto res = std::make_shared<JobResult>();
    QEventLoop loop;
    QObject::connect(job, &QKeychain::Job::finished, &loop, [res, &loop](QKeychain::Job* j) {
        res->done = true;
        res->error = j->error();
        res->message = j->errorString();
        if (auto* r = qobject_cast<QKeychain::ReadPasswordJob*>(j)) res->text = r->textData();
        loop.quit();
    });
    QTimer::singleShot(kKeychainWaitMs, &loop, &QEventLoop::quit);
    job->setAutoDelete(true);
    job->start();
    if (!res->done) loop.exec();
    if (!res->done) {
        qWarning().noquote() << "OS keychain did not answer within" << kKeychainWaitMs / 1000 << "s: secrets are kept for this session only";
        g_keychain_failed = true;
        return *res;
    }
    if (res->error == QKeychain::NoBackendAvailable || res->error == QKeychain::AccessDeniedByUser ||
        res->error == QKeychain::OtherError) {
        if (!g_keychain_failed)
            qWarning().noquote() << "OS keychain not usable (" << res->message << "): secrets are kept for this session only";
        g_keychain_failed = true;
    }
    return *res;
}
#endif
}  // namespace

bool SecretStore::available() {
#ifdef _WIN32
    return true;
#elif defined(SWA_HAVE_QTKEYCHAIN)
    return !g_keychain_failed;
#else
    return false;
#endif
}

QString SecretStore::backend() {
#ifdef _WIN32
    return "Windows Credential Manager";
#elif defined(SWA_HAVE_QTKEYCHAIN)
    if (g_keychain_failed) return "session memory (no OS keychain running)";
#ifdef __APPLE__
    return "macOS Keychain";
#else
    return "Secret Service (libsecret)";
#endif
#else
    return "session memory (built without an OS keychain)";
#endif
}

void SecretStore::set_session_only(bool on) { g_session_only = on; }

void SecretStore::set_environment_name(const QString& name, const QString& env) { g_env_names.insert(name, env); }

bool SecretStore::write(const QString& name, const QString& secret) {
    if (g_session_only) {
        g_session_secrets[name] = secret;
        return true;
    }
#ifdef _WIN32
    const std::wstring t = target(name).toStdWString();
    const QByteArray blob = secret.toUtf8();
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<LPWSTR>(t.c_str());
    cred.CredentialBlobSize = static_cast<DWORD>(blob.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(blob.constData()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    static const std::wstring user = L"swa";
    cred.UserName = const_cast<LPWSTR>(user.c_str());
    return CredWriteW(&cred, 0) == TRUE;
#else
#ifdef SWA_HAVE_QTKEYCHAIN
    if (!g_keychain_failed) {
        auto* job = new QKeychain::WritePasswordJob("ShareWatchingApp");
        job->setKey(name);
        job->setTextData(secret);
        if (run_job(job).error == QKeychain::NoError) {
            g_session_secrets.remove(name);
            g_keychain_cache[name] = secret;
            return true;
        }
    }
    g_keychain_cache.remove(name);  // the session value below is the current one
#endif
    g_session_secrets[name] = secret;  // never written to a plain file
    return true;
#endif
}

QString SecretStore::read_stored(const QString& name) {
    if (g_session_only) return g_session_secrets.value(name);
#ifdef _WIN32
    const std::wstring t = target(name).toStdWString();
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(t.c_str(), CRED_TYPE_GENERIC, 0, &cred)) return {};
    const QString out = QString::fromUtf8(reinterpret_cast<const char*>(cred->CredentialBlob),
                                          static_cast<int>(cred->CredentialBlobSize));
    CredFree(cred);
    return out;
#else
    if (g_session_secrets.contains(name)) return g_session_secrets.value(name);
#ifdef SWA_HAVE_QTKEYCHAIN
    if (const auto it = g_keychain_cache.constFind(name); it != g_keychain_cache.constEnd()) return *it;
    if (!g_keychain_failed) {
        auto* job = new QKeychain::ReadPasswordJob("ShareWatchingApp");
        job->setKey(name);
        const auto r = run_job(job);
        if (r.error == QKeychain::NoError) {
            g_keychain_cache[name] = r.text;
            return r.text;
        }
    }
#endif
    return {};
#endif
}

QString SecretStore::read(const QString& name, QString* source) {
    QString v = read_stored(name);
    if (!v.isEmpty()) {
        if (source) *source = g_session_only || g_session_secrets.contains(name) ? "session" : "keychain";
        return v;
    }
    // Fallback: the provider's standard environment variable (e.g. APCA_API_KEY_ID).
    const QString env = g_env_names.value(name);
    if (!env.isEmpty() && qEnvironmentVariableIsSet(env.toUtf8().constData())) {
        v = qEnvironmentVariable(env.toUtf8().constData()).trimmed();
        if (!v.isEmpty()) {
            if (source) *source = "environment";
            return v;
        }
    }
    if (source) source->clear();
    return {};
}

bool SecretStore::remove(const QString& name) {
    if (g_session_only) return g_session_secrets.remove(name) > 0;
#ifdef _WIN32
    const std::wstring t = target(name).toStdWString();
    return CredDeleteW(t.c_str(), CRED_TYPE_GENERIC, 0) == TRUE;
#else
    bool removed = g_session_secrets.remove(name) > 0;
#ifdef SWA_HAVE_QTKEYCHAIN
    g_keychain_cache.remove(name);  // whatever the delete answers, the next read asks the keychain
    if (!g_keychain_failed) {
        auto* job = new QKeychain::DeletePasswordJob("ShareWatchingApp");
        job->setKey(name);
        removed = run_job(job).error == QKeychain::NoError || removed;
    }
#endif
    return removed;
#endif
}

QString sha256_file(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return QString::fromLatin1(h.result().toHex());
}

QString sha256_bytes(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

}  // namespace swa::base
