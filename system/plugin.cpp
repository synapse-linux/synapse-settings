// SPDX-License-Identifier: MIT
#include "bridge.h"
#include "pair_bridge.h"
#include <QQmlExtensionPlugin>
#include <QQmlEngine>
#include <QTranslator>
#include <QCoreApplication>
#include <QLocale>
#include <QFile>
#include <QRegularExpression>
#include <cstring>

class SystemStrings final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool ready READ ready CONSTANT)
public:
    explicit SystemStrings(QObject *parent = nullptr) : QObject(parent) {
        ready_ = fallback_.load(QStringLiteral(":/synapse-system/i18n/en_US.qm"));
        QString locale;
        for (const char *name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
            locale = qEnvironmentVariable(name);
            if (!locale.isEmpty()) break;
        }
        if (locale.isEmpty()) locale = QLocale::system().name();
        static const QRegularExpression format(QStringLiteral("^[a-zA-Z]{2,3}(?:[_-][a-zA-Z]{2})?(?:\\.[a-zA-Z0-9_-]{1,32})?(?:@[a-zA-Z]{1,16})?$"));
        if (locale.size() > 64 || !format.match(locale).hasMatch()) return;
        const QString modifier = locale.contains('@') ? locale.section('@', 1).toLower() : QString();
        QString stem = locale.section('@', 0, 0).section('.', 0, 0).replace('-', '_');
        const QString language = stem.section('_', 0, 0).toLower();
        stem = stem.contains('_') ? language + '_' + stem.section('_', 1).toUpper() : language;
        QStringList candidates;
        if (!modifier.isEmpty()) candidates << stem + '@' + modifier << language + '@' + modifier;
        candidates << stem << language << QLocale(stem).name();
        // Candidate paths still resolve only to the 64 embedded, package-owned catalogs.
        for (const auto &candidate : candidates)
            if (selected_.load(QStringLiteral(":/synapse-system/i18n/%1.qm").arg(candidate))) break;
    }
    bool ready() const { return ready_; }
    Q_INVOKABLE QString text(const QString &id) const {
        if (id.size() > 96 || !id.startsWith(QStringLiteral("synapse.settings.system."))) return QStringLiteral("Unavailable");
        const QByteArray key = id.toUtf8();
        QString value = selected_.translate(nullptr, key.constData());
        if (value.isEmpty()) value = fallback_.translate(nullptr, key.constData());
        return value.isEmpty() ? QStringLiteral("Unavailable") : value;
    }
private:
    QTranslator selected_, fallback_;
    bool ready_ = false;
};
class SystemPlugin final : public QQmlExtensionPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)
public:
    void registerTypes(const char *uri) override {
        if (!uri || std::strcmp(uri, "Synapse.Settings.System")) return;
        qmlRegisterType<SystemBackend>(uri, 1, 0, "SystemBackend");
        qmlRegisterType<BluetoothPairing>(uri, 1, 0, "BluetoothPairing");
        qmlRegisterSingletonType<SystemStrings>(uri, 1, 0, "SystemStrings",
            [](QQmlEngine *, QJSEngine *) { return new SystemStrings; });
        qmlRegisterModule(uri, 1, 0);
    }
};
#include "plugin.moc"
