// SPDX-License-Identifier: Apache-2.0
#include "store/setting_keys.hpp"

#include <QSet>

#include <cmath>
#include <optional>

#include "store/stores.hpp"

namespace swa::store {

namespace {

bool is_container(const QVariant& v) {
    const int t = v.typeId();
    return t == QMetaType::QVariantList || t == QMetaType::QStringList || t == QMetaType::QVariantMap;
}

template <class T>
std::optional<T> read(const QVariant& v);

template <>
std::optional<bool> read(const QVariant& v) {
    const QString s = v.toString().trimmed().toLower();
    if (s == "true" || s == "1" || s == "on" || s == "yes") return true;
    if (s == "false" || s == "0" || s == "off" || s == "no") return false;
    return std::nullopt;
}
template <>
std::optional<int> read(const QVariant& v) {
    bool ok = false;
    const int n = v.toInt(&ok);
    return ok ? std::optional(n) : std::nullopt;
}
template <>
std::optional<double> read(const QVariant& v) {
    bool ok = false;
    const double d = v.toDouble(&ok);
    return ok && std::isfinite(d) ? std::optional(d) : std::nullopt;
}
template <>
std::optional<QString> read(const QVariant& v) {
    return is_container(v) ? std::nullopt : std::optional(v.toString());
}
template <>
std::optional<QStringList> read(const QVariant& v) {
    return is_container(v) && v.typeId() != QMetaType::QVariantMap ? std::optional(v.toStringList()) : std::nullopt;
}
template <>
std::optional<QVariantMap> read(const QVariant& v) {
    return v.typeId() == QMetaType::QVariantMap ? std::optional(v.toMap()) : std::nullopt;
}

}  // namespace

bool keys::waits(const QString& name) {
    static const QSet<QString> marked = [] {
        QSet<QString> s;
        for_each([&](const auto& k) {
            if (k.waits) s.insert(k.name);
        });
        return s;
    }();
    return marked.contains(name) || name.startsWith(QLatin1String(kBrokerPrefix)) || name.startsWith(QLatin1String(kUseForPrefix));
}

template <class T>
T get_setting(UserStore& u, const SettingKey<T>& key) {
    const QVariant v = u.setting(key.name);
    if (!v.isValid() || v.isNull()) return key.def;
    const auto t = read<T>(v);
    if (!t) return key.def;
    return key.in_range ? key.in_range(*t) : *t;
}

template <class T>
bool set_setting(UserStore& u, const SettingKey<T>& key, const std::type_identity_t<T>& value) {
    if (value == key.def && !u.has_setting(key.name)) return true;
    return u.set_setting(key.name, QVariant::fromValue(value));
}

template <class T>
bool setting_damaged(UserStore& u, const SettingKey<T>& key) {
    return u.has_setting(key.name) && !read<T>(u.setting(key.name));
}

#define SWA_SETTING_TYPE(T)                                     \
    template T get_setting<T>(UserStore&, const SettingKey<T>&); \
    template bool set_setting<T>(UserStore&, const SettingKey<T>&, const std::type_identity_t<T>&); \
    template bool setting_damaged<T>(UserStore&, const SettingKey<T>&);
SWA_SETTING_TYPE(bool)
SWA_SETTING_TYPE(int)
SWA_SETTING_TYPE(double)
SWA_SETTING_TYPE(QString)
SWA_SETTING_TYPE(QStringList)
SWA_SETTING_TYPE(QVariantMap)
#undef SWA_SETTING_TYPE

}  // namespace swa::store
