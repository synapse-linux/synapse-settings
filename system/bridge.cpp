// SPDX-License-Identifier: MIT
#include "bridge.h"
#include "scan_command.h"
#include "outputs_command.h"
#include <climits>
#include "../gui/audio_command_p.h"
#include <QJsonArray>
#include <QDateTime>
#include <QTimeZone>
#include <climits>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTimer>
#include <QVector>
#include <sys/stat.h>

namespace {
constexpr int outputLimit = 131072;
bool opaque(const QString &v) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return re.match(v).hasMatch();
}
bool oneOf(const QString &v, std::initializer_list<const char *> list) {
    for (const auto *s : list) if (v == QLatin1String(s)) return true;
    return false;
}
bool controlId(const QString &v) {
    return oneOf(v, {"connect", "disconnect", "trust", "untrust", "radio-on", "radio-off"});
}
bool boundedLabel(const QJsonValue &v) {
    if (!v.isString()) return false;
    const QString s = v.toString();
    if (s.isEmpty() || s.toUtf8().size() > 255 || QString::fromUtf8(s.toUtf8()) != s) return false;
    for (const QChar c : s)
        if (c.unicode() < 32 || (c.unicode() >= 127 && c.unicode() <= 159) ||
            (c.unicode() >= 0x202a && c.unicode() <= 0x202e) ||
            (c.unicode() >= 0x2066 && c.unicode() <= 0x2069)) return false;
    static const QRegularExpression mac(QStringLiteral("(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}"));
    return !mac.match(s).hasMatch();
}
bool integer(const QJsonValue &v, int low, int high) {
    return v.isDouble() && v.toDouble() >= low && v.toDouble() <= high && v.toDouble() == v.toInt();
}
bool reasonId(const QJsonValue &v) {
    return v.isString() && oneOf(v.toString(), {"none", "provider-unavailable", "unsupported-provider", "backend-error",
        "limit-exceeded", "no-devices", "profile-held", "session-unavailable", "not-writable", "state-conflict",
        "request-failed", "readback-failed"});
}
}

QJsonObject SystemContract::document(const QByteArray &payload, bool *valid) {
    *valid = false;
    if (payload.isEmpty() || payload.size() > outputLimit) return {};
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString decoded = utf8.decode(payload);
    Q_UNUSED(decoded);
    if (utf8.hasError()) return {};
    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(payload, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) return {};
    // QJsonDocument otherwise accepts duplicate keys. Compare decoded keys per
    // object, including escaped spellings, with a bounded structural stack.
    QVector<QSet<QString>> keys;
    QVector<char> containers;
    int strings = 0;
    for (qsizetype i = 0; i < payload.size(); ++i) {
        const char c = payload[i];
        if (c == '{' || c == '[') {
            if (containers.size() >= 16) return {};
            containers.append(c); keys.append(QSet<QString>());
        } else if (c == '}' || c == ']') {
            if (containers.isEmpty()) return {};
            containers.removeLast(); keys.removeLast();
        } else if (c == '"') {
            if (++strings > 2048) return {};
            const qsizetype start = i++;
            for (; i < payload.size() && payload[i] != '"'; ++i)
                if (payload[i] == '\\') ++i;
            if (i >= payload.size()) return {};
            qsizetype next = i + 1;
            while (next < payload.size() && (payload[next] == ' ' || payload[next] == '\n' || payload[next] == '\r' || payload[next] == '\t')) ++next;
            const auto scalar = QJsonDocument::fromJson('[' + payload.mid(start, i - start + 1) + ']');
            if (!scalar.isArray() || scalar.array().size() != 1 || !scalar.array().at(0).isString()) return {};
            const QString text = scalar.array().at(0).toString();
            // Validate ignored future fields too: QJson accepts escaped NUL and
            // isolated UTF-16 surrogates, which are not part of our wire contract.
            if (text.contains(QChar(0)) || QString::fromUtf8(text.toUtf8()) != text) return {};
            if (next < payload.size() && payload[next] == ':') {
                if (containers.isEmpty() || containers.last() != '{') return {};
                const QString &key = text;
                if (keys.last().contains(key) || keys.last().size() >= 32) return {};
                keys.last().insert(key);
            }
        }
    }
    if (!containers.isEmpty()) return {};
    *valid = true;
    return doc.object();
}

SystemBackend::SystemBackend(QObject *parent) : QObject(parent) {}
void SystemBackend::setDomain(const QString &value) {
    if (!domain_.isEmpty() || !oneOf(value, {"bluetooth", "display", "power"})) return;
    domain_ = value; emit changed();
}
void SystemBackend::setActive(bool value) {
    if (active_ == value) return;
    active_ = value;
    if (!active_) armedConfirmation_.clear();
    emit changed();
    if (active_ && !loaded_) refresh();
}
void SystemBackend::refresh() {
    if (!active_ || busy_ || pending_ || domain_.isEmpty()) return;
    command({domain_, QStringLiteral("inventory"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("inventory"));
}
void SystemBackend::refreshOutputs() {
    if (!active_ || busy_ || pending_ || domain_ != QStringLiteral("display")) return;
    command({domain_, QStringLiteral("outputs-inventory"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("outputs-inventory"));
}
void SystemBackend::refreshBatteries() {
    if (!active_ || busy_ || pending_ || domain_ != QStringLiteral("power")) return;
    command({domain_, QStringLiteral("batteries-inventory"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("batteries-inventory"));
}
void SystemBackend::refreshPower() {
    if (!active_ || busy_ || pending_ || domain_ != QStringLiteral("power")) return;
    command({domain_, QStringLiteral("provider-inventory"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("provider-inventory"));
}
void SystemBackend::prepareBatteryAware(bool enabled) {
    if (!active_ || busy_ || pending_ || uncertain_ || !powerAvailable_ || domain_ != QStringLiteral("power") || !opaque(powerId_) ||
        !powerDetails_.value(QStringLiteral("batteryKnown")).toBool() || !powerDetails_.value(QStringLiteral("holdsKnown")).toBool() ||
        powerDetails_.value(QStringLiteral("holds")).toInt() != 0 || powerDetails_.value(QStringLiteral("batteryAware")).toBool() == enabled) return;
    plannedId_ = powerId_; plannedKind_ = QStringLiteral("battery"); plannedValue_ = enabled ? 1 : 0;
    plannedControl_ = enabled ? QStringLiteral("battery-aware-enable") : QStringLiteral("battery-aware-disable");
    confirmation_.clear(); armedConfirmation_.clear(); powerOutcome_.clear();
    command({domain_, QStringLiteral("battery-plan"), plannedId_, enabled ? QStringLiteral("enable") : QStringLiteral("disable"),
             QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("battery-plan"));
}
void SystemBackend::refreshRfkill() {
    if (!active_ || busy_ || pending_ || domain_ != QStringLiteral("bluetooth")) return;
    command({domain_, QStringLiteral("rfkill-inventory"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("rfkill-inventory"));
}
void SystemBackend::prepareRfkill(const QString &id) {
    if (!active_ || busy_ || pending_ || uncertain_ || !rfkillAvailable_ || domain_ != QStringLiteral("bluetooth") || !opaque(id)) return;
    for (const auto &value : rfkillItems_) {
        const auto row = value.toMap();
        if (row.value(QStringLiteral("id")) != id || !row.value(QStringLiteral("unblockAvailable")).toBool()) continue;
        plannedId_ = id; plannedKind_ = QStringLiteral("rfkill"); plannedControl_ = QStringLiteral("rfkill-unblock");
        plannedLabel_ = row.value(QStringLiteral("label")).toString();
        confirmation_.clear(); armedConfirmation_.clear(); rfkillOutcome_.clear();
        command({domain_, QStringLiteral("rfkill-plan"), id, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("rfkill-plan"));
        return;
    }
}
void SystemBackend::setLevel(const QString &id, int level) {
    if (!active_ || busy_ || pending_ || uncertain_ || level < 1 || level > 100) return;
    for (const auto &v : items_) {
        const auto row = v.toMap();
        if (row.value(QStringLiteral("id")).toString() == id && row.value(QStringLiteral("kind")) == QStringLiteral("backlight") && row.value(QStringLiteral("writable")).toBool()) {
            drafts_.insert(id, level);
            draftRevision_ = (draftRevision_ + 1) % 1000000;
            emit draftsChanged(); return;
        }
    }
}
void SystemBackend::prepare(const QString &id) {
    if (domain_ == QStringLiteral("bluetooth")) { prepareScan(id); return; }
    if (!active_ || busy_ || pending_ || uncertain_ || !available_ || !opaque(id)) return;
    for (const auto &v : items_) {
        const auto row = v.toMap();
        if (row.value(QStringLiteral("id")).toString() != id || !row.value(QStringLiteral("writable")).toBool()) continue;
        plannedControl_.clear();
        plannedId_ = id; plannedKind_ = row.value(QStringLiteral("kind")).toString();
        plannedValue_ = plannedKind_ == QStringLiteral("backlight") ? drafts_.value(id, row.value(QStringLiteral("level")).toInt()) : 1;
        if (plannedValue_ < 1 || plannedValue_ > 100) return;
        command({domain_, QStringLiteral("plan"), id, QString::number(plannedValue_), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("plan"));
        return;
    }
}
void SystemBackend::prepareScan(const QString &id) {
    if (!active_ || busy_ || pending_ || uncertain_ || !available_ || domain_ != QStringLiteral("bluetooth") || !opaque(id)) return;
    for (const auto &value : items_) {
        const auto row = value.toMap();
        if (row.value(QStringLiteral("id")) != id || !row.value(QStringLiteral("scanAvailable")).toBool()) continue;
        plannedId_ = id; plannedKind_ = QStringLiteral("adapter"); plannedControl_ = QStringLiteral("scan");
        confirmation_.clear(); armedConfirmation_.clear(); scanOutcome_.clear();
        command({domain_, QStringLiteral("scan-plan"), id, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("scan-plan"));
        return;
    }
}
void SystemBackend::cancelScan() {
    if (!active_ || !scanRunning_ || !scanCommand_ || scanStopRequested_) return;
    scanStopRequested_ = true; scanCommand_->cancel(); emit changed();
}
void SystemBackend::prepareControl(const QString &id, const QString &action) {
    if (!active_ || busy_ || pending_ || uncertain_ || !available_ || domain_ != QStringLiteral("bluetooth") || !opaque(id) || !controlId(action)) return;
    for (const auto &v : items_) {
        const auto row = v.toMap();
        if (row.value(QStringLiteral("id")).toString() != id || !row.value(QStringLiteral("controls")).toStringList().contains(action)) continue;
        plannedId_ = id; plannedKind_ = row.value(QStringLiteral("kind")).toString(); plannedControl_ = action;
        confirmation_.clear(); armedConfirmation_.clear();
        command({domain_, QStringLiteral("control-plan"), id, action, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("control-plan"));
        return;
    }
}
void SystemBackend::prepareForget(const QString &id) {
    if (!active_ || busy_ || pending_ || uncertain_ || !available_ || domain_ != QStringLiteral("bluetooth") || !opaque(id)) return;
    for (const auto &v : items_) {
        const auto row = v.toMap();
        if (row.value(QStringLiteral("id")).toString() != id || !row.value(QStringLiteral("forgettable")).toBool()) continue;
        plannedId_ = id; plannedKind_ = QStringLiteral("device"); plannedControl_ = QStringLiteral("forget");
        confirmation_.clear(); armedConfirmation_.clear();
        command({domain_, QStringLiteral("forget-plan"), id, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("forget-plan"));
        return;
    }
}
void SystemBackend::prepareBlock(const QString &id, const QString &action) {
    if (!active_ || busy_ || pending_ || uncertain_ || !available_ || domain_ != QStringLiteral("bluetooth") || !opaque(id) || !oneOf(action, {"block", "unblock"})) return;
    for (const auto &v : items_) {
        const auto row = v.toMap();
        if (row.value(QStringLiteral("id")).toString() != id || !row.value(QStringLiteral("blockControls")).toStringList().contains(action)) continue;
        plannedId_ = id; plannedKind_ = QStringLiteral("device"); plannedControl_ = action;
        confirmation_.clear(); armedConfirmation_.clear();
        command({domain_, QStringLiteral("block-plan"), id, action, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("block-plan"));
        return;
    }
}
void SystemBackend::cancelPlan() {
    if (!active_ || busy_ || !pending_) return;
    pending_ = false; confirmation_.clear(); armedConfirmation_.clear();
    status_ = QStringLiteral("cancelled"); emit changed();
}
void SystemBackend::armConfirmation() {
    if (active_ && !busy_ && pending_ && !uncertain_) armedConfirmation_ = confirmation_;
}
void SystemBackend::cancelConfirmationPress() { armedConfirmation_.clear(); }
void SystemBackend::confirm() {
    const QString armed = armedConfirmation_;
    armedConfirmation_.clear();
    if (!active_ || busy_ || !pending_ || uncertain_ || !opaque(confirmation_) || armed != confirmation_) return;
    const QString ack = confirmation_;
    // Consume before dispatch; double-click, hide/show and load never replay it.
    confirmation_.clear(); pending_ = false;
    if (plannedKind_ == QStringLiteral("battery")) {
        command({domain_, QStringLiteral("battery-apply"), plannedId_, plannedValue_ ? QStringLiteral("enable") : QStringLiteral("disable"),
                 QStringLiteral("--confirm"), ack, QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("battery-apply"));
        return;
    }
    if (plannedControl_ == QStringLiteral("scan")) {
        command({domain_, QStringLiteral("scan-apply"), plannedId_, QStringLiteral("--confirm"), ack,
            QStringLiteral("--cancel-fd"), QStringLiteral("3"), QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("scan-apply"));
        return;
    }
    if (plannedControl_ == QStringLiteral("rfkill-unblock")) {
        command({domain_, QStringLiteral("rfkill-apply"), plannedId_, QStringLiteral("--confirm"), ack,
            QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("rfkill-apply"));
        return;
    }
    if (plannedControl_ == QStringLiteral("forget")) {
        command({domain_, QStringLiteral("forget-apply"), plannedId_, QStringLiteral("--confirm"), ack,
            QStringLiteral("--format"), QStringLiteral("json")}, QStringLiteral("forget-apply"));
        return;
    }
    const QString phase = oneOf(plannedControl_, {"block", "unblock"}) ? QStringLiteral("block-apply") :
        plannedControl_.isEmpty() ? QStringLiteral("apply") : QStringLiteral("control-apply");
    command({domain_, phase, plannedId_, plannedControl_.isEmpty() ? QString::number(plannedValue_) : plannedControl_, QStringLiteral("--confirm"), ack,
             QStringLiteral("--format"), QStringLiteral("json")}, phase);
}
void SystemBackend::command(const QStringList &arguments, const QString &phase) {
    busy_ = true;
    scanRunning_ = phase == QStringLiteral("scan-apply"); scanStopRequested_ = false;
    status_ = QStringLiteral("busy");
    emit changed();
    QString program = QStringLiteral("/usr/bin/synapse-settings");
#ifdef SYNAPSE_SYSTEM_GUI_TEST_CORE
    program = QStringLiteral(SYNAPSE_SYSTEM_GUI_TEST_CORE);
#else
    struct stat st {};
    if (::lstat(program.toUtf8().constData(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & (0022 | S_ISUID | S_ISGID)) != 0 || (st.st_mode & 0111) == 0) {
        QTimer::singleShot(0, this, [this, phase] { finished(phase, -1, {}, QStringLiteral("backend-unavailable")); });
        return;
    }
#endif
    QStringList argv = arguments;
    argv.prepend(QStringLiteral("system"));
    if (phase == QStringLiteral("outputs-inventory")) {
        auto *process = new OutputsCommand(program,
            [this, phase](int code, const QByteArray &payload, const QString &error) { finished(phase, code, payload, error); }, this);
        process->start(); return;
    }
    if (scanRunning_) {
        scanCommand_ = new ScanCommand(program, argv,
            [this, phase](int code, const QByteArray &payload, const QString &error) {
                scanCommand_ = nullptr; finished(phase, code, payload, error);
            }, this);
        scanCommand_->start(); return;
    }
    auto *process = new AudioCommand(program, argv, outputLimit, (phase == QStringLiteral("control-apply") || phase == QStringLiteral("forget-apply") || phase == QStringLiteral("block-apply")) ? 28000 : 14000,
        [this, phase](int code, const QByteArray &payload, const QString &error) { finished(phase, code, payload, error); }, this);
    process->start();
}
bool SystemBackend::decodeInventory(const QJsonObject &o, int exitCode) {
    if (o.value(QStringLiteral("schema")) != QStringLiteral("synapse.settings.system.inventory/v1") ||
        o.value(QStringLiteral("domain")) != domain_ || !o.value(QStringLiteral("available")).isBool() ||
        !reasonId(o.value(QStringLiteral("reason"))) || !o.value(QStringLiteral("revision")).isString() ||
        !integer(o.value(QStringLiteral("holds")), 0, 32) || !o.value(QStringLiteral("items")).isArray()) return false;
    const bool available = o.value(QStringLiteral("available")).toBool();
    const auto array = o.value(QStringLiteral("items")).toArray();
    const int maximum = domain_ == QStringLiteral("display") ? 8 : domain_ == QStringLiteral("power") ? 3 : 48;
    if (array.size() > maximum || exitCode != (available ? 0 : 3) ||
        (available && (!opaque(o.value(QStringLiteral("revision")).toString()) || array.isEmpty())) ||
        (!available && (!array.isEmpty() || !o.value(QStringLiteral("revision")).toString().isEmpty()))) return false;
    QVariantList rows; QSet<QString> ids; int activeProfiles = 0;
    for (const auto &v : array) {
        if (!v.isObject()) return false;
        const auto row = v.toObject();
        const auto id = row.value(QStringLiteral("id")).toString();
        const auto kind = row.value(QStringLiteral("kind")).toString();
        const auto state = row.value(QStringLiteral("state")).toString();
        if (!opaque(id) || ids.contains(id) || !boundedLabel(row.value(QStringLiteral("label"))) ||
            !integer(row.value(QStringLiteral("level")), 0, 100) || !row.value(QStringLiteral("writable")).isBool()) return false;
        const int level = row.value(QStringLiteral("level")).toInt();
        const bool writable = row.value(QStringLiteral("writable")).toBool();
        if (row.contains(QStringLiteral("pairable")) && !row.value(QStringLiteral("pairable")).isBool()) return false;
        const bool pairable = row.value(QStringLiteral("pairable")).toBool();
        if (row.contains(QStringLiteral("forgettable")) && !row.value(QStringLiteral("forgettable")).isBool()) return false;
        const bool forgettable = row.value(QStringLiteral("forgettable")).toBool();
        if (forgettable && (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("device"))) return false;
        if (pairable && (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("device") || state == QStringLiteral("paired"))) return false;
        if (domain_ == QStringLiteral("bluetooth")) {
            if (kind == QStringLiteral("adapter")) {
                if (!oneOf(state, {"on", "off"}) || (writable && state != QStringLiteral("on")) || level != 0) return false;
            } else if (kind != QStringLiteral("device") || !oneOf(state, {"paired", "connected", "unpaired"}) || writable || level != 0) return false;
        } else if (domain_ == QStringLiteral("display")) {
            if (kind != QStringLiteral("backlight") || state != QStringLiteral("available")) return false;
        } else {
            if (kind != QStringLiteral("profile") || !oneOf(state, {"active", "available"}) || level > 1 ||
                !oneOf(row.value(QStringLiteral("label")).toString(), {"power-saver", "balanced", "performance"}) ||
                (state == QStringLiteral("active")) != (level == 1) || (writable && (level == 1 || o.value(QStringLiteral("holds")).toInt() != 0))) return false;
            activeProfiles += level;
        }
        const bool scanAvailable = row.value(QStringLiteral("scanAvailable")).toBool();
        const bool discoveringKnown = row.contains(QStringLiteral("discovering"));
        if (row.contains(QStringLiteral("scanAvailable")) && !row.value(QStringLiteral("scanAvailable")).isBool()) return false;
        if ((scanAvailable || discoveringKnown) && (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("adapter"))) return false;
        if (discoveringKnown && !row.value(QStringLiteral("discovering")).isBool()) return false;
        if (scanAvailable && (state != QStringLiteral("on") || !discoveringKnown)) return false;
        QStringList controls, blockControls;
        const bool blockedKnown = row.contains(QStringLiteral("blocked"));
        const bool blocked = row.value(QStringLiteral("blocked")).toBool();
        if (blockedKnown && (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("device") || !row.value(QStringLiteral("blocked")).isBool() || (blocked && pairable))) return false;
        if (row.contains(QStringLiteral("blockControls"))) {
            if (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("device") || !row.value(QStringLiteral("blockControls")).isArray()) return false;
            const auto actions = row.value(QStringLiteral("blockControls")).toArray();
            if (actions.size() > 1) return false;
            if (!actions.isEmpty()) {
                const QString expected = blocked ? QStringLiteral("unblock") : QStringLiteral("block");
                if (!blockedKnown || actions.first() != expected) return false;
                blockControls.append(expected);
            }
        }
        const bool trustedKnown = row.contains(QStringLiteral("trusted"));
        if (trustedKnown && (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("device") || !row.value(QStringLiteral("trusted")).isBool())) return false;
        QString radioState = QStringLiteral("unknown");
        if (row.contains(QStringLiteral("radioState"))) {
            radioState = row.value(QStringLiteral("radioState")).toString();
            if (domain_ != QStringLiteral("bluetooth") || kind != QStringLiteral("adapter") ||
                !oneOf(radioState, {"unknown", "on", "off", "off-enabling", "on-disabling", "off-blocked"})) return false;
        }
        if (scanAvailable && radioState != QStringLiteral("unknown") && radioState != QStringLiteral("on")) return false;
        if (row.contains(QStringLiteral("controls"))) {
            if (domain_ != QStringLiteral("bluetooth") || !row.value(QStringLiteral("controls")).isArray()) return false;
            const auto actions = row.value(QStringLiteral("controls")).toArray();
            if (actions.size() > (kind == QStringLiteral("adapter") ? 1 : 2)) return false;
            for (const auto &value : actions) {
                const QString action = value.toString();
                if (!controlId(action) || controls.contains(action)) return false;
                if (kind == QStringLiteral("adapter")) {
                    if ((action != (state == QStringLiteral("on") ? QStringLiteral("radio-off") : QStringLiteral("radio-on"))) ||
                        (radioState != QStringLiteral("unknown") && radioState != state)) return false;
                } else {
                    if ((blocked && oneOf(action, {"connect", "trust"})) || action.startsWith(QStringLiteral("radio-")) ||
                        (action == QStringLiteral("connect") && state != QStringLiteral("paired")) ||
                        (action == QStringLiteral("disconnect") && state != QStringLiteral("connected"))) return false;
                    if (action == QStringLiteral("trust") || action == QStringLiteral("untrust")) {
                        if (!trustedKnown || row.value(QStringLiteral("trusted")).toBool() != (action == QStringLiteral("untrust")) ||
                            (action == QStringLiteral("trust") && state == QStringLiteral("unpaired"))) return false;
                    }
                }
                controls.append(action);
            }
        }
        ids.insert(id);
        rows.append(QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("kind"), kind},
            {QStringLiteral("label"), row.value(QStringLiteral("label")).toString()}, {QStringLiteral("state"), state},
            {QStringLiteral("level"), level}, {QStringLiteral("writable"), writable}, {QStringLiteral("pairable"), pairable},
            {QStringLiteral("controls"), controls}, {QStringLiteral("blockControls"), blockControls},
            {QStringLiteral("blockedKnown"), blockedKnown}, {QStringLiteral("blocked"), blocked},
            {QStringLiteral("scanAvailable"), scanAvailable}, {QStringLiteral("discoveringKnown"), discoveringKnown},
            {QStringLiteral("discovering"), row.value(QStringLiteral("discovering")).toBool()},
            {QStringLiteral("forgettable"), forgettable}, {QStringLiteral("trustedKnown"), trustedKnown},
            {QStringLiteral("trusted"), row.value(QStringLiteral("trusted")).toBool()}, {QStringLiteral("radioState"), radioState}});
    }
    if (available && domain_ == QStringLiteral("power") && activeProfiles != 1) return false;
    // Keep drafts for surviving exact identities; never transfer a draft to a replacement device.
    for (auto it = drafts_.begin(); it != drafts_.end();) {
        if (!ids.contains(it.key())) it = drafts_.erase(it); else ++it;
    }
    if (items_ != rows) { items_ = rows; emit itemsChanged(); }
    available_ = available; reason_ = o.value(QStringLiteral("reason")).toString();
    return true;
}
bool SystemBackend::decodeTransaction(const QJsonObject &o, int exitCode, bool apply) {
    if (o.value(QStringLiteral("schema")) != (apply ? QStringLiteral("synapse.settings.system.apply/v1") : QStringLiteral("synapse.settings.system.plan/v1")) ||
        o.value(QStringLiteral("domain")) != domain_ || o.value(QStringLiteral("id")) != plannedId_ ||
        !integer(o.value(QStringLiteral("requested")), 1, 100) || o.value(QStringLiteral("requested")).toInt() != plannedValue_ ||
        !integer(o.value(QStringLiteral("effective")), 0, 100) ||
        !integer(o.value(QStringLiteral("original")), 0, 100) || !integer(o.value(QStringLiteral("observed")), 0, 100) ||
        !o.value(QStringLiteral("attempted")).isBool() || !o.value(QStringLiteral("applied")).isBool() ||
        !reasonId(o.value(QStringLiteral("reason"))) || !o.value(QStringLiteral("status")).isString()) return false;
    const QString status = o.value(QStringLiteral("status")).toString();
    const bool attempted = o.value(QStringLiteral("attempted")).toBool();
    const bool applied = o.value(QStringLiteral("applied")).toBool();
    if ((!apply && !oneOf(status, {"planned", "unavailable"})) ||
        (apply && !oneOf(status, {"applied", "uncertain", "conflict", "unavailable"}))) return false;
    if (status == QStringLiteral("planned") || status == QStringLiteral("applied")) {
        if (exitCode != 0 || o.value(QStringLiteral("kind")) != plannedKind_ || !boundedLabel(o.value(QStringLiteral("label"))) ||
            o.value(QStringLiteral("reason")) != QStringLiteral("none") || applied != apply || attempted != apply) return false;
        if (apply && (o.value(QStringLiteral("effective")).toInt() != effectiveValue_ ||
                      o.value(QStringLiteral("observed")).toInt() != effectiveValue_)) return false;
        if (!apply) {
            effectiveValue_ = o.value(QStringLiteral("effective")).toInt();
            if ((plannedKind_ == QStringLiteral("backlight") && effectiveValue_ < 1) ||
                (plannedKind_ == QStringLiteral("profile") && effectiveValue_ != 1) ||
                (plannedKind_ == QStringLiteral("adapter") && effectiveValue_ != 0)) return false;
            const auto ack = o.value(QStringLiteral("confirmation")).toString();
            if (!opaque(ack)) return false;
            confirmation_ = ack; pending_ = true;
            plannedLabel_ = o.value(QStringLiteral("label")).toString();
        }
    } else {
        if (exitCode != (status == QStringLiteral("conflict") ? 4 : status == QStringLiteral("unavailable") ? 3 : 1) || applied ||
            attempted != (status == QStringLiteral("uncertain"))) return false;
        if (status == QStringLiteral("uncertain")) uncertain_ = true;
        else available_ = false;
    }
    status_ = status; reason_ = o.value(QStringLiteral("reason")).toString(); return true;
}
bool SystemBackend::decodeControl(const QJsonObject &o, int exitCode, bool apply, BluetoothFamily family) {
    const bool forget = family == BluetoothFamily::Forget, block = family == BluetoothFamily::Block;
    if (forget != (plannedControl_ == QStringLiteral("forget")) || block != oneOf(plannedControl_, {"block", "unblock"})) return false;
    const QString schema = block
        ? (apply ? QStringLiteral("synapse.settings.bluetooth.block.result/v1") : QStringLiteral("synapse.settings.bluetooth.block.plan/v1"))
        : forget ? (apply ? QStringLiteral("synapse.settings.bluetooth.forget.result/v1") : QStringLiteral("synapse.settings.bluetooth.forget.plan/v1"))
        : (apply ? QStringLiteral("synapse.settings.bluetooth.control.result/v1") : QStringLiteral("synapse.settings.bluetooth.control.plan/v1"));
    const QStringList fields = {QStringLiteral("schema"), QStringLiteral("id"), QStringLiteral("action"), QStringLiteral("kind"),
        QStringLiteral("label"), QStringLiteral("status"), QStringLiteral("reason"), QStringLiteral("requested"), QStringLiteral("original"),
        QStringLiteral("observed"), QStringLiteral("connectedDevices"), QStringLiteral("attempted"), QStringLiteral("applied")};
    if (o.size() != fields.size() + (apply ? 0 : 1)) return false;
    for (const auto &key : fields) if (!o.contains(key)) return false;
    if (o.value(QStringLiteral("schema")) != schema ||
        o.value(QStringLiteral("id")) != plannedId_ || o.value(QStringLiteral("action")) != plannedControl_ || (!forget && !block && !controlId(plannedControl_)) ||
        !o.value(QStringLiteral("kind")).isString() || !oneOf(o.value(QStringLiteral("kind")).toString(), {"", "device", "adapter"}) ||
        ((forget || block) && o.value(QStringLiteral("kind")) == QStringLiteral("adapter")) ||
        !o.value(QStringLiteral("label")).isString() || (!o.value(QStringLiteral("label")).toString().isEmpty() && !boundedLabel(o.value(QStringLiteral("label")))) ||
        !oneOf(o.value(QStringLiteral("reason")).toString(), {"none", "provider-unavailable", "unsupported-provider", "backend-error", "limit-exceeded", "no-devices", "not-writable", "state-conflict", "request-failed", "readback-failed"}) ||
        !o.value(QStringLiteral("requested")).isBool() ||
        !o.value(QStringLiteral("original")).isBool() || !(o.value(QStringLiteral("observed")).isBool() || o.value(QStringLiteral("observed")).isNull()) ||
        !integer(o.value(QStringLiteral("connectedDevices")), 0, (forget || block) ? 1 : 48) || !o.value(QStringLiteral("attempted")).isBool() || !o.value(QStringLiteral("applied")).isBool()) return false;
    const bool requested = oneOf(plannedControl_, {"connect", "trust", "radio-on", "block"});
    if (o.value(QStringLiteral("requested")).toBool() != requested) return false;
    const QString status = o.value(QStringLiteral("status")).toString();
    const bool success = status == QStringLiteral("planned") || status == QStringLiteral("applied");
    if ((!apply && !oneOf(status, {"planned", "unavailable"})) || (apply && !oneOf(status, {"applied", "unavailable", "conflict", "uncertain"})) ||
        exitCode != (success ? 0 : status == QStringLiteral("unavailable") ? 3 : status == QStringLiteral("conflict") ? 4 : 1) ||
        o.value(QStringLiteral("attempted")).toBool() != (apply && (success || status == QStringLiteral("uncertain"))) ||
        o.value(QStringLiteral("applied")).toBool() != (apply && success) ||
        (o.value(QStringLiteral("reason")) == QStringLiteral("none")) != success) return false;
    if (!apply && (!o.value(QStringLiteral("confirmation")).isString() || (success ? !opaque(o.value(QStringLiteral("confirmation")).toString()) : !o.value(QStringLiteral("confirmation")).toString().isEmpty()))) return false;
    if (success) {
        if (o.value(QStringLiteral("kind")) != plannedKind_ || !boundedLabel(o.value(QStringLiteral("label"))) || !o.value(QStringLiteral("observed")).isBool() ||
            o.value(QStringLiteral("original")).toBool() == requested) return false;
        if (apply) {
            if (o.value(QStringLiteral("observed")).toBool() != requested || o.value(QStringLiteral("original")).toBool() != plannedOriginal_ ||
                o.value(QStringLiteral("connectedDevices")).toInt() != plannedConnected_ || o.value(QStringLiteral("label")) != plannedLabel_) return false;
        } else {
            if (o.value(QStringLiteral("observed")).toBool() != o.value(QStringLiteral("original")).toBool()) return false;
            confirmation_ = o.value(QStringLiteral("confirmation")).toString(); pending_ = true;
            plannedLabel_ = o.value(QStringLiteral("label")).toString(); plannedOriginal_ = o.value(QStringLiteral("original")).toBool();
            plannedConnected_ = o.value(QStringLiteral("connectedDevices")).toInt();
        }
    } else if (status == QStringLiteral("uncertain")) uncertain_ = true;
    else available_ = false;
    status_ = status; reason_ = o.value(QStringLiteral("reason")).toString(); return true;
}
bool SystemBackend::decodeScan(const QJsonObject &o, int exitCode, bool apply) {
    const QStringList fields = {QStringLiteral("schema"), QStringLiteral("id"), QStringLiteral("label"), QStringLiteral("status"), QStringLiteral("reason"),
        QStringLiteral("durationMs"), QStringLiteral("attempted"), QStringLiteral("started"), QStringLiteral("stopAttempted"),
        QStringLiteral("sessionReleased"), QStringLiteral("cancelRequested"), QStringLiteral("discovering")};
    if (o.size() != fields.size() + (apply ? 0 : 1)) return false;
    for (const auto &key : fields) if (!o.contains(key)) return false;
    for (const auto *key : {"attempted", "started", "stopAttempted", "sessionReleased", "cancelRequested"})
        if (!o.value(QLatin1String(key)).isBool()) return false;
    const QString status = o.value(QStringLiteral("status")).toString(), reason = o.value(QStringLiteral("reason")).toString();
    const bool attempted = o.value(QStringLiteral("attempted")).toBool(), started = o.value(QStringLiteral("started")).toBool();
    const bool stop = o.value(QStringLiteral("stopAttempted")).toBool(), released = o.value(QStringLiteral("sessionReleased")).toBool();
    const bool cancelled = o.value(QStringLiteral("cancelRequested")).toBool();
    const bool planned = status == QStringLiteral("planned"), complete = status == QStringLiteral("complete"), cancelledResult = status == QStringLiteral("cancelled");
    const bool good = planned || complete || cancelledResult;
    if (plannedControl_ != QStringLiteral("scan") || o.value(QStringLiteral("id")) != plannedId_ ||
        o.value(QStringLiteral("schema")) != (apply ? QStringLiteral("synapse.settings.bluetooth.scan.result/v1") : QStringLiteral("synapse.settings.bluetooth.scan.plan/v1")) ||
        !integer(o.value(QStringLiteral("durationMs")), 5000, 5000) ||
        !(o.value(QStringLiteral("discovering")).isNull() || o.value(QStringLiteral("discovering")).isBool()) ||
        !o.value(QStringLiteral("label")).isString() || (!o.value(QStringLiteral("label")).toString().isEmpty() && !boundedLabel(o.value(QStringLiteral("label")))) ||
        !oneOf(reason, {"none", "provider-unavailable", "unsupported-provider", "backend-error", "limit-exceeded", "no-devices", "not-writable", "state-conflict", "request-failed", "readback-failed", "channel-unavailable", "protocol-error", "cancelled"}) ||
        (!apply && (!oneOf(status, {"planned", "unavailable"}) || attempted || cancelled)) ||
        (apply && !oneOf(status, {"complete", "cancelled", "unavailable", "conflict", "uncertain"})) ||
        exitCode != (good ? 0 : status == QStringLiteral("unavailable") ? 3 : status == QStringLiteral("conflict") ? 4 : 1) ||
        (!attempted && (started || stop || released)) || (!started && stop) || (released && !stop) ||
        (!good && (released || oneOf(reason, {"none", "cancelled"}))) ||
        ((status == QStringLiteral("unavailable") || status == QStringLiteral("conflict")) && attempted) ||
        (status == QStringLiteral("uncertain") && !attempted) ||
        ((planned || complete) && reason != QStringLiteral("none")) ||
        (cancelledResult && (!cancelled || reason != QStringLiteral("cancelled"))) ||
        (complete && (!attempted || !released || cancelled)) ||
        (cancelledResult && attempted && !released)) return false;
    if ((planned || complete || (cancelledResult && attempted)) &&
        (!o.value(QStringLiteral("discovering")).isBool() || !boundedLabel(o.value(QStringLiteral("label"))))) return false;
    if (apply && good && o.value(QStringLiteral("label")) != plannedLabel_) return false;
    if (!apply) {
        const auto ack = o.value(QStringLiteral("confirmation"));
        if (!ack.isString() || (planned ? !opaque(ack.toString()) : !ack.toString().isEmpty())) return false;
        if (planned) { confirmation_ = ack.toString(); plannedLabel_ = o.value(QStringLiteral("label")).toString(); pending_ = true; }
    }
    if (status == QStringLiteral("uncertain")) uncertain_ = true;
    if (apply) scanOutcome_ = status;
    status_ = status; reason_ = reason; return true;
}
bool SystemBackend::decodeRfkill(const QJsonObject &o, int exitCode, bool inventory, bool apply) {
    const QString prefix = QStringLiteral("synapse.settings.bluetooth.rfkill.");
    const QString schema = prefix + (inventory ? QStringLiteral("inventory/v1") : apply ? QStringLiteral("result/v1") : QStringLiteral("plan/v1"));
    const QString reason = o.value(QStringLiteral("reason")).toString();
    if (domain_ != QStringLiteral("bluetooth") || o.value(QStringLiteral("schema")) != schema ||
        !oneOf(reason, {"none", "provider-unavailable", "access-denied", "unsupported-provider", "backend-error", "limit-exceeded", "identity-unavailable",
                       "state-conflict", "no-devices", "hardware-blocked", "already-unblocked", "not-writable", "request-failed", "readback-failed"})) return false;
    auto states = [](const QJsonObject &row, bool nullable) {
        const auto soft = row.value(QStringLiteral("softBlocked")), hard = row.value(QStringLiteral("hardBlocked"));
        const QString why = row.value(QStringLiteral("hardBlockReason")).toString();
        if (nullable && soft.isNull() && hard.isNull()) return why == QStringLiteral("unknown");
        return soft.isBool() && hard.isBool() && (hard.toBool() ? oneOf(why, {"signal", "not-owner", "signal-and-not-owner", "unknown"}) : why == QStringLiteral("none"));
    };
    if (inventory) {
        if (o.size() != 4 || !o.value(QStringLiteral("available")).isBool() || !o.value(QStringLiteral("items")).isArray() ||
            !oneOf(reason, {"none", "provider-unavailable", "access-denied", "unsupported-provider", "backend-error", "limit-exceeded", "identity-unavailable", "state-conflict", "no-devices"})) return false;
        const bool available = o.value(QStringLiteral("available")).toBool(); const auto array = o.value(QStringLiteral("items")).toArray();
        if (array.size() > 32 || exitCode != (available ? 0 : 3) || available != !array.isEmpty() || available != (reason == QStringLiteral("none"))) return false;
        QVariantList rows; QSet<QString> ids;
        for (const auto &v : array) {
            if (!v.isObject()) return false;
            const auto row = v.toObject(); const QString id = row.value(QStringLiteral("id")).toString(), why = row.value(QStringLiteral("reason")).toString();
            if (row.size() != 7 || !opaque(id) || ids.contains(id) || !boundedLabel(row.value(QStringLiteral("label"))) ||
                row.value(QStringLiteral("label")).toString().toUtf8().size() > 127 || !states(row, false) || !row.value(QStringLiteral("unblockAvailable")).isBool()) return false;
            const bool allowed = row.value(QStringLiteral("unblockAvailable")).toBool();
            const bool soft = row.value(QStringLiteral("softBlocked")).toBool(), hard = row.value(QStringLiteral("hardBlocked")).toBool();
            const QString expected = hard ? QStringLiteral("hardware-blocked") : !soft ? QStringLiteral("already-unblocked") : allowed ? QStringLiteral("none") : QStringLiteral("not-writable");
            if (why != expected || (allowed && (!soft || hard))) return false;
            ids.insert(id); rows.append(row.toVariantMap());
        }
        rfkillItems_ = rows; rfkillAvailable_ = available; rfkillReason_ = reason; return true;
    }
    if (o.size() != (apply ? 10 : 11) || o.value(QStringLiteral("id")) != plannedId_ || !states(o, true) ||
        !o.value(QStringLiteral("label")).isString() || o.value(QStringLiteral("label")).toString().toUtf8().size() > 127 ||
        (!o.value(QStringLiteral("label")).toString().isEmpty() && !boundedLabel(o.value(QStringLiteral("label")))) ||
        !o.value(QStringLiteral("attempted")).isBool() || !o.value(QStringLiteral("applied")).isBool() || reason == QStringLiteral("no-devices")) return false;
    const QString status = o.value(QStringLiteral("status")).toString();
    const bool attempted = o.value(QStringLiteral("attempted")).toBool(), applied = o.value(QStringLiteral("applied")).toBool();
    const bool planned = status == QStringLiteral("planned"), success = status == QStringLiteral("applied"), uncertain = status == QStringLiteral("uncertain");
    const bool unavailable = status == QStringLiteral("unavailable"), conflict = status == QStringLiteral("conflict");
    if (!planned && !success && !uncertain && !unavailable && !conflict) return false;
    if (exitCode != (planned || success ? 0 : uncertain ? 1 : conflict ? 4 : 3) ||
        (!apply && !planned && !unavailable) || (apply && planned) || applied != success || attempted != (success || uncertain) ||
        ((planned || success) != (reason == QStringLiteral("none"))) ||
        (conflict && reason != QStringLiteral("state-conflict")) ||
        (uncertain != oneOf(reason, {"request-failed", "readback-failed"}))) return false;
    const auto soft = o.value(QStringLiteral("softBlocked")), hard = o.value(QStringLiteral("hardBlocked"));
    if ((planned || success) && (!soft.isBool() || soft.toBool() != planned || !hard.isBool() || hard.toBool())) return false;
    if ((planned || attempted) && o.value(QStringLiteral("label")) != plannedLabel_) return false;
    if (!hard.isNull() && o.value(QStringLiteral("label")).toString().isEmpty()) return false;
    if (apply) { if (o.contains(QStringLiteral("confirmation"))) return false; rfkillOutcome_ = status; }
    else {
        const auto ack = o.value(QStringLiteral("confirmation"));
        if (!ack.isString() || (planned ? !opaque(ack.toString()) : !ack.toString().isEmpty())) return false;
        if (planned) { confirmation_ = ack.toString(); pending_ = true; }
    }
    if (uncertain) uncertain_ = true;
    status_ = status; reason_ = reason; return true;
}
bool SystemBackend::decodeBatteries(const QJsonObject &o, int exitCode) {
    if (domain_ != QStringLiteral("power") || o.size() != 5 ||
        o.value(QStringLiteral("schema")) != QStringLiteral("synapse.settings.power.batteries.inventory/v1") ||
        !o.value(QStringLiteral("available")).isBool() || !o.value(QStringLiteral("items")).isArray()) return false;
    const bool available = o.value(QStringLiteral("available")).toBool();
    const QString reason = o.value(QStringLiteral("reason")).toString();
    const auto onBattery = o.value(QStringLiteral("onBattery"));
    if ((!onBattery.isNull() && !onBattery.isBool()) || !oneOf(reason, {"none", "provider-unavailable", "access-denied", "backend-error", "protocol-error", "limit-exceeded", "state-conflict", "timeout"}) ||
        available != (reason == QStringLiteral("none")) || exitCode != (available ? 0 : 3)) return false;
    const auto items = o.value(QStringLiteral("items")).toArray();
    if (items.size() > 8 || (!available && (!items.isEmpty() || !onBattery.isNull()))) return false;
    struct Number { const char *key; qint64 low, high; };
    static const Number numbers[] = {{"updatedAt",1,253402300799LL},{"percentageMilliPercent",0,100000},
        {"energyMilliWh",0,10000000},{"fullMilliWh",0,10000000},{"designMilliWh",0,10000000},{"healthMilliPercent",0,100000},
        {"rateMilliW",0,10000000},{"cycles",1,INT_MAX},{"timeToEmptySeconds",1,31536000},{"timeToFullSeconds",1,31536000},
        {"thresholdStartPercent",0,100},{"thresholdEndPercent",0,100},{"thresholdSettings",0,7}};
    QVariantList rows; QSet<QString> ids;
    for (const auto &v : items) {
        if (!v.isObject()) return false;
        const auto row = v.toObject(); const QString id = row.value(QStringLiteral("id")).toString(), state = row.value(QStringLiteral("state")).toString();
        if (row.size() != 18 || !opaque(id) || ids.contains(id) || !row.value(QStringLiteral("present")).isBool() ||
            !oneOf(state, {"unknown", "charging", "discharging", "empty", "fully-charged", "pending-charge", "pending-discharge"})) return false;
        ids.insert(id); const bool present = row.value(QStringLiteral("present")).toBool();
        QVariantMap projected{{QStringLiteral("id"),id},{QStringLiteral("present"),present},{QStringLiteral("state"),state}};
        for (const auto &n : numbers) {
            const auto key = QLatin1String(n.key); const auto value = row.value(key);
            if (!value.isNull() && (!value.isDouble() || value.toDouble() < double(n.low) || value.toDouble() > double(n.high) ||
                value.toDouble() != double(value.toInteger(-1)))) return false;
            if (!present && !value.isNull()) return false;
            projected.insert(key, value.toInteger()); projected.insert(QString(key) + QStringLiteral("Known"), !value.isNull());
        }
        for (const char *name : {"thresholdSupported", "thresholdEnabled"}) {
            const auto key = QLatin1String(name); const auto value = row.value(key);
            if ((!value.isNull() && !value.isBool()) || (!present && !value.isNull())) return false;
            projected.insert(key, value.toBool()); projected.insert(QString(key) + QStringLiteral("Known"), value.isBool());
        }
        if ((!present && state != QStringLiteral("unknown")) ||
            (state != QStringLiteral("charging") && !row.value(QStringLiteral("timeToFullSeconds")).isNull()) ||
            (state != QStringLiteral("discharging") && !row.value(QStringLiteral("timeToEmptySeconds")).isNull()) ||
            (!oneOf(state, {"charging", "discharging"}) && !row.value(QStringLiteral("rateMilliW")).isNull()) ||
            ((row.value(QStringLiteral("fullMilliWh")).isNull() || row.value(QStringLiteral("designMilliWh")).isNull()) && !row.value(QStringLiteral("healthMilliPercent")).isNull())) return false;
        projected.insert(QStringLiteral("updatedAtText"), row.value(QStringLiteral("updatedAt")).isNull() ? QString() :
            QDateTime::fromSecsSinceEpoch(row.value(QStringLiteral("updatedAt")).toInteger(), QTimeZone::UTC).toString(Qt::ISODate));
        rows.append(projected);
    }
    batteriesAvailable_ = available; batteriesReason_ = reason; batteriesItems_ = rows;
    batteriesSummary_ = {{QStringLiteral("onBatteryKnown"),onBattery.isBool()},{QStringLiteral("onBattery"),onBattery.toBool()}};
    return true;
}
bool SystemBackend::decodePower(const QJsonObject &o, int exitCode, bool inventory, bool apply) {
    if (domain_ != QStringLiteral("power")) return false;
    const QString reason = o.value(QStringLiteral("reason")).toString();
    if (inventory) {
        if (o.size() != 8 || o.value(QStringLiteral("schema")) != QStringLiteral("synapse.settings.power.provider.inventory/v1") ||
            !o.value(QStringLiteral("available")).isBool() || !o.value(QStringLiteral("id")).isString() ||
            !oneOf(reason, {"none", "provider-unavailable", "unsupported-provider", "backend-error", "access-denied", "state-conflict"}) ||
            !oneOf(o.value(QStringLiteral("degradation")).toString(), {"unknown", "none", "lap-detected", "high-operating-temperature", "other"})) return false;
        const bool available = o.value(QStringLiteral("available")).toBool();
        const auto battery = o.value(QStringLiteral("batteryAware")), holds = o.value(QStringLiteral("holds")), active = o.value(QStringLiteral("activeProfile"));
        const QString id = o.value(QStringLiteral("id")).toString();
        if ((!battery.isNull() && !battery.isBool()) || (!holds.isNull() && !integer(holds, 0, 32)) ||
            available != (reason == QStringLiteral("none")) || exitCode != (available ? 0 : 3)) return false;
        if (available) {
            if (!opaque(id) || !oneOf(active.toString(), {"power-saver", "balanced", "performance"})) return false;
        } else if (!id.isEmpty() || !active.isNull() || !holds.isNull() || !battery.isNull() || o.value(QStringLiteral("degradation")) != QStringLiteral("unknown")) return false;
        powerAvailable_ = available; powerReason_ = reason; powerId_ = id;
        powerDetails_ = {{QStringLiteral("activeProfile"), active.toString()}, {QStringLiteral("holdsKnown"), !holds.isNull()},
            {QStringLiteral("holds"), holds.toInt()}, {QStringLiteral("batteryKnown"), battery.isBool()}, {QStringLiteral("batteryAware"), battery.toBool()},
            {QStringLiteral("degradation"), o.value(QStringLiteral("degradation")).toString()}};
        return true;
    }
    const QStringList fields = {QStringLiteral("schema"), QStringLiteral("id"), QStringLiteral("requested"), QStringLiteral("original"),
        QStringLiteral("observed"), QStringLiteral("status"), QStringLiteral("reason"), QStringLiteral("attempted"), QStringLiteral("applied")};
    if (o.size() != fields.size() + (apply ? 0 : 1)) return false;
    for (const auto &key : fields) if (!o.contains(key)) return false;
    if (plannedKind_ != QStringLiteral("battery") || o.value(QStringLiteral("id")) != plannedId_ ||
        o.value(QStringLiteral("schema")) != (apply ? QStringLiteral("synapse.settings.power.battery.result/v1") : QStringLiteral("synapse.settings.power.battery.plan/v1")) ||
        !o.value(QStringLiteral("requested")).isBool() || o.value(QStringLiteral("requested")).toBool() != (plannedValue_ != 0) ||
        !o.value(QStringLiteral("attempted")).isBool() || !o.value(QStringLiteral("applied")).isBool() ||
        !oneOf(reason, {"none", "provider-unavailable", "unsupported-provider", "backend-error", "access-denied", "state-conflict", "state-unavailable",
            "profile-held", "already-set", "identity-lost", "request-failed", "readback-mismatch"})) return false;
    const auto original = o.value(QStringLiteral("original")), observed = o.value(QStringLiteral("observed"));
    if ((!original.isNull() && !original.isBool()) || (!observed.isNull() && !observed.isBool())) return false;
    const QString status = o.value(QStringLiteral("status")).toString();
    const bool planned = status == QStringLiteral("planned"), success = status == QStringLiteral("applied"), uncertain = status == QStringLiteral("uncertain");
    if (!oneOf(status, {"planned", "applied", "unavailable", "conflict", "uncertain"}) || (!apply && (success || uncertain)) || (apply && planned) ||
        exitCode != (planned || success ? 0 : uncertain ? 1 : status == QStringLiteral("conflict") ? 4 : 3) ||
        o.value(QStringLiteral("attempted")).toBool() != (success || uncertain) || o.value(QStringLiteral("applied")).toBool() != success ||
        (reason == QStringLiteral("none")) != (planned || success)) return false;
    if ((planned || success || uncertain) && (!original.isBool() || original.toBool() == (plannedValue_ != 0))) return false;
    if ((planned || success) && (!observed.isBool() || observed.toBool() != (success ? plannedValue_ != 0 : original.toBool()))) return false;
    if (apply && (success || uncertain) && original.toBool() != plannedOriginal_) return false;
    if (!apply) {
        const auto ack = o.value(QStringLiteral("confirmation"));
        if (!ack.isString() || (planned ? !opaque(ack.toString()) : !ack.toString().isEmpty())) return false;
        if (planned) { confirmation_ = ack.toString(); plannedOriginal_ = original.toBool(); pending_ = true; }
    } else powerOutcome_ = status;
    if (uncertain) uncertain_ = true;
    status_ = status; reason_ = reason; return true;
}
bool SystemBackend::decodeOutputs(const QJsonObject &o, int exitCode) {
    if (domain_ != QStringLiteral("display") || o.size() != 5 ||
        o.value(QStringLiteral("schema")) != QStringLiteral("synapse.settings.display.outputs.inventory/v1") ||
        !o.value(QStringLiteral("available")).isBool() || !o.value(QStringLiteral("reason")).isString() ||
        !integer(o.value(QStringLiteral("protocolVersion")), 0, 4) || !o.value(QStringLiteral("items")).isArray()) return false;
    const bool available = o.value(QStringLiteral("available")).toBool();
    const QString reason = o.value(QStringLiteral("reason")).toString();
    const int version = o.value(QStringLiteral("protocolVersion")).toInt();
    const auto items = o.value(QStringLiteral("items")).toArray();
    if (!oneOf(reason, {"none", "provider-unavailable", "session-unavailable", "access-denied", "unsupported-provider", "backend-error",
            "protocol-error", "limit-exceeded", "identity-unavailable", "state-conflict", "timeout", "no-devices"}) ||
        available != (reason == QStringLiteral("none")) || (available ? exitCode != 0 || version == 0 || items.isEmpty() : exitCode != 3 || version != 0 || !items.isEmpty()) || items.size() > 8) return false;
    QVariantList rows; QSet<QString> ids, names, allModes;
    static const QRegularExpression namePattern(QStringLiteral("^[A-Za-z0-9-]{1,63}$"));
    const auto optionalInteger = [](const QJsonValue &v, int lo, int hi) { return v.isNull() || integer(v, lo, hi); };
    for (const auto &v : items) {
        if (!v.isObject()) return false;
        const auto h = v.toObject(); const QString id = h.value(QStringLiteral("id")).toString(), label = h.value(QStringLiteral("label")).toString();
        if (h.size() != 10 || !opaque(id) || ids.contains(id) || allModes.contains(id) || !namePattern.match(label).hasMatch() || names.contains(label) ||
            !h.value(QStringLiteral("enabled")).isBool() || !h.value(QStringLiteral("modes")).isArray()) return false;
        const auto current = h.value(QStringLiteral("currentModeId"));
        if (!current.isNull() && (!current.isString() || !opaque(current.toString()))) return false;
        for (const auto *key : {"x", "y"}) if (!optionalInteger(h.value(QLatin1String(key)), INT_MIN, INT_MAX)) return false;
        if (h.value(QStringLiteral("x")).isNull() != h.value(QStringLiteral("y")).isNull() ||
            !optionalInteger(h.value(QStringLiteral("scale256")), 1, 8192) || !optionalInteger(h.value(QStringLiteral("transform")), 0, 7)) return false;
        const auto vrr = h.value(QStringLiteral("adaptiveSync"));
        if ((!vrr.isNull() && !vrr.isBool()) || (version < 4 && !vrr.isNull())) return false;
        const bool enabled = h.value(QStringLiteral("enabled")).toBool();
        if (!enabled) for (const auto *key : {"currentModeId", "x", "y", "transform", "scale256", "adaptiveSync"})
            if (!h.value(QLatin1String(key)).isNull()) return false;
        const auto modes = h.value(QStringLiteral("modes")).toArray();
        if (modes.size() > 64) return false;
        QVariantList projected; QSet<QString> ownedModes;
        for (const auto &value : modes) {
            if (!value.isObject()) return false;
            const auto m = value.toObject(); const QString modeId = m.value(QStringLiteral("id")).toString();
            if (m.size() != 5 || !opaque(modeId) || allModes.contains(modeId) || ids.contains(modeId) || modeId == id || !m.value(QStringLiteral("preferred")).isBool() ||
                !optionalInteger(m.value(QStringLiteral("width")), 1, 65535) || !optionalInteger(m.value(QStringLiteral("height")), 1, 65535) ||
                m.value(QStringLiteral("width")).isNull() != m.value(QStringLiteral("height")).isNull() ||
                !optionalInteger(m.value(QStringLiteral("refreshMilliHz")), 1, 2000000)) return false;
            allModes.insert(modeId); ownedModes.insert(modeId);
            if (allModes.size() > 128) return false;
            projected.append(QVariantMap{{QStringLiteral("sizeKnown"), !m.value(QStringLiteral("width")).isNull()},
                {QStringLiteral("width"), m.value(QStringLiteral("width")).toInt()}, {QStringLiteral("height"), m.value(QStringLiteral("height")).toInt()},
                {QStringLiteral("refreshKnown"), !m.value(QStringLiteral("refreshMilliHz")).isNull()}, {QStringLiteral("refreshMilliHz"), m.value(QStringLiteral("refreshMilliHz")).toInt()},
                {QStringLiteral("preferred"), m.value(QStringLiteral("preferred")).toBool()}, {QStringLiteral("current"), current.isString() && modeId == current.toString()}});
        }
        if (current.isString() && !ownedModes.contains(current.toString())) return false;
        ids.insert(id); names.insert(label);
        rows.append(QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("label"), label}, {QStringLiteral("enabled"), enabled},
            {QStringLiteral("positionKnown"), !h.value(QStringLiteral("x")).isNull()}, {QStringLiteral("x"), h.value(QStringLiteral("x")).toInt()},
            {QStringLiteral("y"), h.value(QStringLiteral("y")).toInt()}, {QStringLiteral("scaleKnown"), !h.value(QStringLiteral("scale256")).isNull()},
            {QStringLiteral("scale256"), h.value(QStringLiteral("scale256")).toInt()}, {QStringLiteral("transformKnown"), !h.value(QStringLiteral("transform")).isNull()},
            {QStringLiteral("transform"), h.value(QStringLiteral("transform")).toInt()}, {QStringLiteral("adaptiveSyncKnown"), vrr.isBool()},
            {QStringLiteral("adaptiveSync"), vrr.toBool()}, {QStringLiteral("currentModeKnown"), current.isString()}, {QStringLiteral("modes"), projected}});
    }
    outputsAvailable_ = available; outputsReason_ = reason; outputsItems_ = rows; return true;
}
void SystemBackend::finished(const QString &phase, int exitCode, const QByteArray &payload, const QString &error) {
    bool valid = false;
    const auto o = SystemContract::document(payload, &valid);
    if (phase == QStringLiteral("batteries-inventory")) {
        valid = valid && error.isEmpty() && decodeBatteries(o, exitCode);
        if (!valid) { batteriesAvailable_ = false; batteriesItems_.clear(); batteriesSummary_.clear(); batteriesReason_ = error.isEmpty() ? QStringLiteral("invalid-contract") : error; }
        busy_ = false;
        status_ = uncertain_ ? QStringLiteral("uncertain") : batteriesAvailable_ ? QStringLiteral("ready") : QStringLiteral("unavailable");
        emit changed(); return; // No manual-profile/provider state, consent or uncertainty is consumed.
    }
    if (phase == QStringLiteral("provider-inventory") || phase.startsWith(QStringLiteral("battery-"))) {
        const bool inventory = phase == QStringLiteral("provider-inventory"), apply = phase == QStringLiteral("battery-apply");
        valid = valid && error.isEmpty() && decodePower(o, exitCode, inventory, apply);
        busy_ = false;
        if (!valid) {
            powerAvailable_ = false; powerDetails_.clear(); powerId_.clear();
            powerReason_ = error.isEmpty() ? QStringLiteral("invalid-contract") : error;
            if (!inventory) { reason_ = powerReason_; pending_ = false; confirmation_.clear(); armedConfirmation_.clear(); }
            if (apply) { uncertain_ = true; powerOutcome_ = QStringLiteral("uncertain"); }
            status_ = QStringLiteral("unavailable");
        } else if (inventory) status_ = powerAvailable_ ? QStringLiteral("ready") : QStringLiteral("unavailable");
        if (uncertain_) status_ = QStringLiteral("uncertain");
        emit changed();
        if (valid && apply && status_ == QStringLiteral("applied") && active_) refreshPower();
        return; // Keep manual profile inventory, drafts and all safety latches independent.
    }
    if (phase == QStringLiteral("outputs-inventory")) {
        valid = valid && error.isEmpty() && decodeOutputs(o, exitCode);
        if (!valid) { outputsAvailable_ = false; outputsItems_.clear(); outputsReason_ = error.isEmpty() ? QStringLiteral("invalid-contract") : error; }
        busy_ = false;
        status_ = uncertain_ ? QStringLiteral("uncertain") : outputsAvailable_ ? QStringLiteral("ready") : QStringLiteral("unavailable");
        emit changed(); return; // Never invalidate backlight state, drafts or the uncertainty latch.
    }
    const bool scan = phase.startsWith(QStringLiteral("scan-"));
    const bool rfkill = phase.startsWith(QStringLiteral("rfkill-"));
    const bool rfInventory = phase == QStringLiteral("rfkill-inventory");
    const bool forget = phase.startsWith(QStringLiteral("forget-")), block = phase.startsWith(QStringLiteral("block-"));
    const bool apply = phase == QStringLiteral("rfkill-apply") || phase == QStringLiteral("scan-apply") || phase == QStringLiteral("apply") || phase == QStringLiteral("control-apply") || phase == QStringLiteral("forget-apply") || phase == QStringLiteral("block-apply");
    const auto family = block ? BluetoothFamily::Block : forget ? BluetoothFamily::Forget : BluetoothFamily::Control;
    valid = error.isEmpty() && valid && (rfkill ? decodeRfkill(o, exitCode, rfInventory, apply) : phase == QStringLiteral("inventory") ? decodeInventory(o, exitCode) : scan ? decodeScan(o, exitCode, apply) :
        (phase.startsWith(QStringLiteral("control-")) || forget || block) ? decodeControl(o, exitCode, apply, family) : decodeTransaction(o, exitCode, apply));
    busy_ = false; loaded_ = true; scanRunning_ = false;
    if (!valid) {
        if (!rfkill) available_ = false;
        reason_ = error.isEmpty() ? QStringLiteral("invalid-contract") : error;
        if (rfkill) {
            rfkillAvailable_ = false; rfkillReason_ = reason_; rfkillItems_.clear();
            if (apply) rfkillOutcome_ = QStringLiteral("uncertain");
        }
        status_ = QStringLiteral("unavailable");
        if (apply) uncertain_ = true;
        if (scan && apply) scanOutcome_ = QStringLiteral("uncertain");
        if (phase == QStringLiteral("inventory")) { items_.clear(); emit itemsChanged(); }
        pending_ = false; confirmation_.clear();
    } else if (phase == QStringLiteral("inventory")) status_ = available_ ? QStringLiteral("ready") : QStringLiteral("unavailable");
    else if (rfInventory) status_ = rfkillAvailable_ ? QStringLiteral("ready") : QStringLiteral("unavailable");
    if (uncertain_) status_ = QStringLiteral("uncertain"); // refresh cannot clear the uncertainty latch
    if (valid && apply && (status_ == QStringLiteral("applied") || (scan && oneOf(status_, {"complete", "cancelled"}))) && !uncertain_) {
        if (status_ == QStringLiteral("applied")) {
            drafts_.remove(plannedId_);
            draftRevision_ = (draftRevision_ + 1) % 1000000;
            emit draftsChanged();
        }
        // Explicit readback refresh only; this callback never plans or retries a write.
        emit changed();
        if (active_) { if (rfkill) refreshRfkill(); else refresh(); }
    } else emit changed();
}
