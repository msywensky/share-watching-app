// SPDX-License-Identifier: Apache-2.0
// swa_base: logging with secret redaction, application paths, OS keychain access.
#pragma once

#include <QString>
#include <QStringList>

namespace swa::base {

// ---------------------------------------------------------------- logging (design §18 privacy)
// Logs are local, rotate at 10 MB x 5, and redact api_token values, Authorization headers and
// every value registered with add_secret (the API key), wherever it appears in a line.
void init_logging(const QString& directory);
// One line to stderr, as the log does. A Windows console gets it as Unicode: the app's bytes are UTF-8 (its manifest),
// which a console on another code page shows as "DUΓÇóΓÇóΓÇó123". A file or a pipe gets the bytes.
void write_stderr(const QString& line);
void add_secret(const QString& secret);
QString redact(const QString& text);
// Account numbers in logs and on screen: the first two characters, a mask and the last three,
// e.g. "DU1234123" -> "DU•••123". Shorter values keep only the last character. add_secret() doesn't
// fit account numbers (it ignores short strings and hides the whole value).
QString mask_account(const QString& account);
QString log_file_path();

// ---------------------------------------------------------------- paths
class Paths {
public:
    // data_dir: market.db, user.db, logs. Defaults to QStandardPaths::AppDataLocation.
    static void init(const QString& data_dir_override = {});
    static QString data_dir();
    static QString scripts_dir();       // user indicator scripts (trusted development directory)
    static QString builds_dir();        // script build trees
    static QString plugin_cache_dir();  // shadow copies of loaded plugin modules
    static QString logs_dir();  // <bin>/logs when writable, else <data_dir>/logs
    // Bundled with the executable (<bin>/share/swa and <bin>/sdk): tzdata, aliases, built-in
    // indicator sources and their prebuilt modules, script templates and the indicator SDK.
    static QString resources_dir();
    static QString tzdata_dir();
    static QString builtin_indicators_dir();
    static QString prebuilt_plugins_dir();  // built-in indicator modules, used without a C++ toolchain
    static QString sdk_dir();           // directory containing lib/cmake/TradingFramework
    static QString templates_dir();
};

// ---------------------------------------------------------------- secrets (P18)
// Provider credentials live only in the OS keychain: Windows Credential Manager, or through
// QtKeychain the macOS Keychain and the Secret Service (libsecret) on Linux. Without a usable
// keychain they are kept in memory for the session only and never written to disk. A secret that
// isn't stored falls back to the provider's standard environment variable (Alpaca:
// APCA_API_KEY_ID and APCA_API_SECRET_KEY).
class SecretStore {
public:
    static bool available();  // an OS keychain is in use (false: session memory only)
    static QString backend(); // e.g. "macOS Keychain", for the settings page
    static bool write(const QString& name, const QString& secret);
    // `source` (optional): "keychain", "session", "environment" or empty when not found.
    static QString read(const QString& name, QString* source = nullptr);
    static QString read_stored(const QString& name);  // keychain or session only, no environment
    static bool remove(const QString& name);
    static void set_environment_name(const QString& name, const QString& env);
    // Keep every secret in session memory and never touch the OS keychain (the test suite, so
    // headless CI never waits for a keychain prompt and the developer's keychain stays clean).
    static void set_session_only(bool on);
};

QString sha256_file(const QString& path);
QString sha256_bytes(const QByteArray& data);

}  // namespace swa::base
