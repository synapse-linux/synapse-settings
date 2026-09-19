// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic as Controls
import Synapse.Settings.System 1.0

Item {
    id: root
    LayoutMirroring.enabled: Qt.locale().textDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true
    required property string domain
    property int hostApiMajor: 0
    property bool active: false
    property color backgroundColor: "#11131b"
    property color surfaceColor: "#1b2030"
    property color surfaceHoverColor: "#252d43"
    property color borderColor: "#3d455b"
    property color accentColor: "#7aa2f7"
    property color textColor: "#c0caf5"
    property color mutedColor: "#7d89a8"
    property color urgentColor: "#f7768e"
    property string fontFamily: "monospace"
    property int radius: 8
    readonly property color onAccentColor: backgroundColor
    readonly property color secondaryTextColor: mutedColor
    readonly property color accentSoftColor: Qt.alpha(accentColor, 0.18)
    readonly property string surfaceApi: "synapse.settings.system.surface/v1"
    readonly property bool effectiveActive: hostApiMajor === 1 && SystemStrings.ready && active && visible && enabled && width > 0 && height > 0
    readonly property bool backendAvailable: backend.available || (root.domain === "display" && backend.outputsAvailable) || (root.domain === "power" && (backend.powerAvailable || backend.batteriesAvailable))
    readonly property bool busy: backend.busy || pairing.busy
    readonly property bool loaded: backend.status !== "not-loaded"
    readonly property bool canHide: backend.canHide && pairing.canHide
    readonly property bool canUnload: false
    readonly property string statusId: hostApiMajor !== 1 ? "unsupported-host-api"
        : !SystemStrings.ready ? "localization-unavailable" : backend.status
    function requestHide() { return root.canHide }
    function requestUnload() { return false }
    function tr(id) { return SystemStrings.text("synapse.settings.system." + id) }
    function batteryNumber(row, key, divisor, decimals) {
        return row[key + "Known"] ? Number(row[key] / divisor).toLocaleString(Qt.locale(), 'f', decimals) : tr("batteries-unknown")
    }
    function batteryBoolean(row, key) {
        return tr(!row[key + "Known"] ? "batteries-unknown" : row[key] ? "batteries-yes" : "batteries-no")
    }
    function batteryProtectionText(row) {
        if (!row.thresholdSupportedKnown) return tr("batteries-protection-unknown")
        if (!row.thresholdSupported) return tr("batteries-protection-unsupported")
        return tr("batteries-thresholds").arg(batteryBoolean(row, "thresholdSupported")).arg(batteryBoolean(row, "thresholdEnabled")) + "\n"
            + tr("batteries-configured-limits").arg(batteryNumber(row, "thresholdStartPercent", 1, 0)).arg(batteryNumber(row, "thresholdEndPercent", 1, 0))
    }
    function rowLabel(row) { return row.kind === "profile" ? tr(row.label) : row.label }
    function controlTitle(control) { return tr((control.startsWith("battery-aware-") ? "power-" : "bluetooth-") + control) }
    function outputModeLabel(mode) {
        var label = mode.sizeKnown ? tr("outputs-size").arg(mode.width).arg(mode.height) : tr("outputs-size-unknown")
        label += " · " + (mode.refreshKnown ? tr("outputs-rate").arg((mode.refreshMilliHz / 1000).toLocaleString(Qt.locale(), "f", 3)) : tr("outputs-rate-unknown"))
        if (mode.current) label += " · " + tr("outputs-current")
        if (mode.preferred) label += " · " + tr("outputs-preferred")
        return label
    }
    function reasonText() {
        if (hostApiMajor !== 1) return tr("unsupported-host-api")
        if (backend.uncertain) return tr("uncertain")
        if (backend.scanRunning) return tr(backend.scanStopRequested ? "scan-stopping" : "scan-running")
        if (backend.busy) return tr("busy")
        if (root.domain === "bluetooth" && !backend.available && backend.rfkillAvailable) return tr("rfkill-bluez-unavailable")
        if (root.domain === "display" && !backend.available && backend.outputsAvailable) return tr("outputs-backlight-unavailable")
        if (root.domain === "power" && !backend.available && backend.batteriesAvailable) return tr("batteries-profiles-unavailable")
        if (backend.reason === "none") return tr("ready")
        if (["no-devices", "profile-held", "session-unavailable", "state-conflict", "not-writable"].indexOf(backend.reason) >= 0)
            return tr(backend.reason)
        return tr("unavailable")
    }
    SystemBackend {
        id: backend
        objectName: "systemBackend"
        domain: root.domain
        active: root.effectiveActive && !pairing.busy && !pairing.pending
    }
    BluetoothPairing {
        id: pairing
        objectName: "bluetoothPairing"
        active: root.effectiveActive && root.domain === "bluetooth"
        inhibited: backend.busy || backend.pending || backend.uncertain
        onCompleted: backend.refresh()
    }
    ColumnLayout {
        anchors.fill: parent
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.tr(root.domain)
                textFormat: Text.PlainText
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 20
                font.bold: true
                wrapMode: Text.WordWrap
            }
            SystemButton {
                objectName: "rfkillRefresh"
                presentation: root
                visible: root.domain === "bluetooth"
                text: root.tr("rfkill-check")
                enabled: root.effectiveActive && !root.busy && !backend.pending && !pairing.pending
                onClicked: backend.refreshRfkill()
            }
            SystemButton {
                objectName: "outputsRefresh"
                presentation: root
                visible: root.domain === "display"
                text: root.tr("outputs-check")
                enabled: root.effectiveActive && !root.busy && !backend.pending && !pairing.pending
                onClicked: backend.refreshOutputs()
            }
            SystemButton {
                objectName: "powerRefresh"
                presentation: root
                visible: root.domain === "power"
                text: root.tr("power-check")
                enabled: root.effectiveActive && !root.busy && !backend.pending && !pairing.pending
                onClicked: backend.refreshPower()
            }
            SystemButton {
                objectName: "systemRefresh"
                presentation: root
                text: root.tr("refresh")
                enabled: root.effectiveActive && !backend.busy && !backend.pending && !pairing.busy && !pairing.pending
                onClicked: backend.refresh()
            }
        }
        Text {
            Layout.fillWidth: true
            text: root.reasonText()
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: backend.uncertain ? root.urgentColor : root.mutedColor
            font.family: root.fontFamily
            font.pixelSize: 12
        }
        SystemButton {
            objectName: "systemScanStop"
            presentation: root
            visible: backend.scanRunning
            enabled: root.effectiveActive && backend.scanRunning && !backend.scanStopRequested
            text: root.tr(backend.scanStopRequested ? "scan-stopping" : "scan-stop")
            onClicked: backend.cancelScan()
        }
        Text {
            objectName: "systemScanOutcome"
            Layout.fillWidth: true
            visible: !backend.busy && ["complete", "cancelled"].indexOf(backend.scanOutcome) >= 0
            text: visible ? root.tr("scan-" + backend.scanOutcome) : ""
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.mutedColor
            font.family: root.fontFamily
            font.pixelSize: 12
        }
        SystemCard {
            Layout.fillWidth: true
            visible: backend.pending
            presentation: root
            ColumnLayout {
                anchors.fill: parent
                Text {
                    Layout.fillWidth: true
                    text: backend.confirmationControl.startsWith("battery-aware-")
                        ? root.tr("confirm-battery-aware").arg(root.controlTitle(backend.confirmationControl))
                        : backend.confirmationControl.length > 0
                        ? root.tr("confirm-control").arg(root.controlTitle(backend.confirmationControl)).arg(backend.confirmationLabel)
                        : root.domain === "bluetooth" ? root.tr("confirm-scan").arg(backend.confirmationLabel)
                        : root.domain === "display" ? root.tr("confirm-brightness").arg(backend.confirmationLabel).arg(backend.confirmationValue)
                        : root.tr("confirm-profile").arg(root.tr(backend.confirmationLabel))
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    font.family: root.fontFamily
                    color: root.textColor
                }
                Text {
                    objectName: "bluetoothControlEffects"
                    Layout.fillWidth: true
                    visible: backend.confirmationControl.length > 0
                    text: visible ? (backend.confirmationControl.startsWith("battery-aware-") ? root.tr("effect-battery-aware") : root.tr("effect-" + backend.confirmationControl) + (["scan", "rfkill-unblock"].indexOf(backend.confirmationControl) >= 0 ? "" : "\n" + root.tr("known-connected").arg(backend.confirmationConnectedDevices))) : ""
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    font.family: root.fontFamily
                    color: root.urgentColor
                }
                RowLayout {
                    SystemButton {
                        objectName: "systemConfirm"
                        presentation: root
                        text: ["forget", "block", "unblock", "rfkill-unblock"].indexOf(backend.confirmationControl) >= 0 ? root.tr("bluetooth-" + backend.confirmationControl) : root.tr("confirm")
                        emphasized: true
                        enabled: root.effectiveActive && backend.pending && !backend.busy
                        onPressed: backend.armConfirmation()
                        onCanceled: backend.cancelConfirmationPress()
                        onClicked: backend.confirm()
                    }
                    SystemButton {
                        objectName: "systemCancel"
                        presentation: root
                        text: root.tr("cancel")
                        enabled: root.effectiveActive && backend.pending && !backend.busy
                        onClicked: backend.cancelPlan()
                    }
                }
            }
        }
        SystemPairingCard {
            Layout.fillWidth: true
            presentation: root
            controller: pairing
        }
        Controls.ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            ColumnLayout {
                width: parent.width
                spacing: 8
                SystemCard {
                    objectName: "batteriesCard"
                    Layout.fillWidth: true
                    visible: root.domain === "power"
                    presentation: root
                    ColumnLayout {
                        anchors.fill: parent
                        Text {
                            Layout.fillWidth: true
                            text: root.tr("batteries-title")
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.textColor
                            font.family: root.fontFamily
                            font.bold: true
                        }
                        SystemButton {
                            objectName: "batteriesRefresh"
                            presentation: root
                            text: root.tr("batteries-check")
                            enabled: root.effectiveActive && !root.busy && !backend.pending
                            onClicked: backend.refreshBatteries()
                        }
                        Text {
                            objectName: "batteriesSummary"
                            Layout.fillWidth: true
                            text: root.tr("batteries-scope") + (backend.batteriesReason === "not-loaded" ? "" : "\n" +
                                (backend.batteriesAvailable ? root.tr("batteries-on-battery").arg(root.batteryBoolean(backend.batteriesSummary, "onBattery")) +
                                    (backend.batteriesItems.length === 0 ? "\n" + root.tr("batteries-empty") : "") : root.tr("batteries-unavailable")))
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                        }
                    }
                }
                Repeater {
                    model: root.domain === "power" ? backend.batteriesItems : []
                    SystemCard {
                        required property var modelData
                        required property int index
                        id: batteryRow
                        objectName: "batteryRow"
                        Layout.fillWidth: true
                        presentation: root
                        ColumnLayout {
                            anchors.fill: parent
                            Text {
                                Layout.fillWidth: true
                                text: root.tr("batteries-number").arg(batteryRow.index + 1) + " — " + root.tr(!batteryRow.modelData.present ? "batteries-absent" : "batteries-state-" + batteryRow.modelData.state)
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.textColor
                                font.family: root.fontFamily
                                font.bold: true
                            }
                            Text {
                                objectName: "batteryMeasurements"
                                Layout.fillWidth: true
                                visible: batteryRow.modelData.present
                                text: root.tr("batteries-charge").arg(root.batteryNumber(batteryRow.modelData, "percentageMilliPercent", 1000, 1)) + "\n"
                                    + root.tr("batteries-energy").arg(root.batteryNumber(batteryRow.modelData, "energyMilliWh", 1000, 2)).arg(root.batteryNumber(batteryRow.modelData, "fullMilliWh", 1000, 2)).arg(root.batteryNumber(batteryRow.modelData, "designMilliWh", 1000, 2)) + "\n"
                                    + root.tr("batteries-health").arg(root.batteryNumber(batteryRow.modelData, "healthMilliPercent", 1000, 1)).arg(root.batteryNumber(batteryRow.modelData, "cycles", 1, 0)) + "\n"
                                    + root.tr("batteries-rate").arg(root.batteryNumber(batteryRow.modelData, "rateMilliW", 1000, 2)) + "\n"
                                    + root.tr("batteries-times").arg(root.batteryNumber(batteryRow.modelData, "timeToEmptySeconds", 60, 0)).arg(root.batteryNumber(batteryRow.modelData, "timeToFullSeconds", 60, 0)) + "\n"
                                    + root.batteryProtectionText(batteryRow.modelData) + "\n"
                                    + root.tr("batteries-updated").arg(batteryRow.modelData.updatedAtKnown ? batteryRow.modelData.updatedAtText : root.tr("batteries-unknown"))
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                        }
                    }
                }
                SystemCard {
                    objectName: "powerDetailsCard"
                    Layout.fillWidth: true
                    visible: root.domain === "power" && backend.powerReason !== "not-loaded"
                    presentation: root
                    ColumnLayout {
                        anchors.fill: parent
                        Text {
                            Layout.fillWidth: true
                            text: root.tr(backend.powerAvailable ? "power-details" : "power-provider-unavailable")
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.textColor
                            font.family: root.fontFamily
                            font.bold: true
                        }
                        Text {
                            objectName: "powerProviderState"
                            Layout.fillWidth: true
                            visible: backend.powerAvailable
                            text: root.tr(backend.powerDetails.batteryKnown ? backend.powerDetails.batteryAware ? "power-battery-aware-on" : "power-battery-aware-off" : "power-battery-aware-unknown") + "\n"
                                + root.tr("power-degradation-" + (backend.powerDetails.degradation || "unknown")) + "\n"
                                + (backend.powerDetails.holdsKnown ? root.tr("power-holds").arg(backend.powerDetails.holds) : root.tr("power-holds-unknown"))
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                        }
                        Text {
                            Layout.fillWidth: true
                            text: root.tr("power-provider-scope")
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                        }
                        SystemButton {
                            objectName: "batteryAwarePrepare"
                            presentation: root
                            text: root.tr(backend.powerDetails.batteryAware ? "power-battery-aware-disable" : "power-battery-aware-enable")
                            enabled: root.effectiveActive && backend.powerAvailable && backend.powerDetails.batteryKnown && backend.powerDetails.holdsKnown
                                && backend.powerDetails.holds === 0 && !root.busy && !backend.pending && !backend.uncertain
                            onClicked: backend.prepareBatteryAware(!backend.powerDetails.batteryAware)
                        }
                        Text {
                            objectName: "powerProviderOutcome"
                            Layout.fillWidth: true
                            visible: backend.powerOutcome === "applied"
                            text: root.tr("power-battery-aware-applied")
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                        }
                    }
                }
                Text {
                    objectName: "rfkillScope"
                    Layout.fillWidth: true
                    visible: root.domain === "bluetooth" && backend.rfkillReason !== "not-loaded"
                    text: root.tr("rfkill-scope") + "\n" + root.tr(backend.rfkillAvailable ? "rfkill-snapshot" : backend.rfkillReason === "no-devices" ? "rfkill-no-devices" : "rfkill-unavailable")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: root.mutedColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                }
                Text {
                    objectName: "rfkillOutcome"
                    Layout.fillWidth: true
                    visible: root.domain === "bluetooth" && backend.rfkillOutcome === "applied"
                    text: root.tr("rfkill-applied")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: root.mutedColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                }
                Repeater {
                    model: backend.rfkillItems
                    SystemCard {
                        id: rfCard
                        required property var modelData
                        Layout.fillWidth: true
                        presentation: root
                        ColumnLayout {
                            anchors.fill: parent
                            Text {
                                Layout.fillWidth: true
                                text: root.tr("rfkill-title").arg(rfCard.modelData.label)
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.textColor
                                font.family: root.fontFamily
                                font.bold: true
                            }
                            Text {
                                objectName: "rfkillState-" + rfCard.modelData.id
                                Layout.fillWidth: true
                                text: root.tr(rfCard.modelData.softBlocked ? "rfkill-soft-blocked" : "rfkill-soft-clear") + "\n"
                                    + root.tr(rfCard.modelData.hardBlocked ? "rfkill-hard-blocked" : "rfkill-hard-clear")
                                    + (rfCard.modelData.hardBlocked ? "\n" + root.tr("rfkill-hard-" + rfCard.modelData.hardBlockReason) : "")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: rfCard.modelData.hardBlocked ? root.urgentColor : root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: !rfCard.modelData.unblockAvailable
                                text: root.tr("rfkill-" + rfCard.modelData.reason)
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            SystemButton {
                                objectName: "rfkillPrepare-" + rfCard.modelData.id
                                presentation: root
                                text: root.tr("bluetooth-rfkill-unblock")
                                enabled: root.effectiveActive && backend.rfkillAvailable && rfCard.modelData.unblockAvailable
                                    && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                onClicked: backend.prepareRfkill(rfCard.modelData.id)
                            }
                        }
                    }
                }
                Repeater {
                    model: backend.items
                    SystemCard {
                        id: card
                        required property var modelData
                        readonly property int requestedLevel: {
                            var revision = backend.draftRevision
                            return backend.requestedLevel(modelData.id, modelData.level)
                        }
                        Layout.fillWidth: true
                        presentation: root
                        ColumnLayout {
                            anchors.fill: parent
                            RowLayout {
                                Text {
                                    Layout.fillWidth: true
                                    text: root.rowLabel(card.modelData)
                                    textFormat: Text.PlainText
                                    wrapMode: Text.WordWrap
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }
                                Text {
                                    text: card.modelData.kind === "backlight" ? card.modelData.level + "%" : root.tr(card.modelData.state)
                                    textFormat: Text.PlainText
                                    color: root.mutedColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 12
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: root.domain === "bluetooth"
                                text: card.modelData.kind === "adapter" ? root.tr("radio-state-" + card.modelData.radioState)
                                    : card.modelData.trustedKnown ? root.tr(card.modelData.trusted ? "trusted" : "not-trusted") : root.tr("trust-unknown")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: card.modelData.kind === "adapter" && card.modelData.discoveringKnown && card.modelData.discovering
                                text: root.tr("discovery-shared")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Text {
                                objectName: "bluetoothBlockedState-" + card.modelData.id
                                Layout.fillWidth: true
                                visible: root.domain === "bluetooth" && card.modelData.kind === "device"
                                text: card.modelData.blockedKnown ? root.tr(card.modelData.blocked ? "device-blocked" : "device-unblocked") : root.tr("block-unknown")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: card.modelData.blockedKnown && card.modelData.blocked ? root.urgentColor : root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                visible: root.domain === "bluetooth"
                                Repeater {
                                    model: card.modelData.controls
                                    SystemButton {
                                        required property string modelData
                                        objectName: "bluetoothControl-" + modelData
                                        presentation: root
                                        text: root.tr("bluetooth-" + modelData)
                                        enabled: root.effectiveActive && backend.available && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                        onClicked: backend.prepareControl(card.modelData.id, modelData)
                                    }
                                }
                                Repeater {
                                    model: card.modelData.blockControls
                                    SystemButton {
                                        required property string modelData
                                        objectName: "bluetoothBlock-" + modelData
                                        presentation: root
                                        text: root.tr("bluetooth-" + modelData)
                                        enabled: root.effectiveActive && backend.available && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                        onClicked: backend.prepareBlock(card.modelData.id, modelData)
                                    }
                                }
                                SystemButton {
                                    objectName: "systemForgetPrepare-" + card.modelData.id
                                    presentation: root
                                    visible: card.modelData.kind === "device"
                                    text: root.tr("bluetooth-forget")
                                    enabled: card.modelData.forgettable === true && root.effectiveActive && backend.available && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                    onClicked: backend.prepareForget(card.modelData.id)
                                }
                            }
                            RowLayout {
                                visible: card.modelData.kind !== "device" || card.modelData.pairable === true
                                SystemSlider {
                                    objectName: "systemBrightness"
                                    presentation: root
                                    Layout.fillWidth: true
                                    visible: card.modelData.kind === "backlight"
                                    from: 1
                                    to: 100
                                    stepSize: 1
                                    value: card.requestedLevel
                                    enabled: root.effectiveActive && backend.available && card.modelData.writable && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                    Accessible.name: root.tr("brightness") + ": " + card.modelData.label
                                    onMoved: backend.setLevel(card.modelData.id, Math.round(value))
                                }
                                SystemButton {
                                    objectName: card.modelData.kind === "device" ? "systemPairPrepare" : "systemPrepare"
                                    presentation: root
                                    text: card.modelData.kind === "device" ? root.tr("pair") : card.modelData.kind === "adapter" ? root.tr("scan")
                                        : card.modelData.kind === "backlight" ? root.tr("set-brightness").arg(card.requestedLevel)
                                        : root.tr("select-profile")
                                    enabled: root.effectiveActive && backend.available && (card.modelData.kind === "adapter" ? card.modelData.scanAvailable : card.modelData.writable || card.modelData.pairable === true) && !root.busy && !backend.pending && !backend.uncertain && !pairing.pending && !pairing.uncertain
                                    onClicked: {
                                        if (card.modelData.kind === "device") pairing.prepare(card.modelData.id)
                                        else if (card.modelData.kind === "adapter") backend.prepareScan(card.modelData.id)
                                        else backend.prepare(card.modelData.id)
                                    }
                                }
                            }
                        }
                    }
                }
                Text {
                    objectName: "outputsScope"
                    Layout.fillWidth: true
                    visible: root.domain === "display" && backend.outputsReason !== "not-loaded"
                    text: root.tr("outputs-scope") + "\n" + root.tr(backend.outputsAvailable ? "outputs-snapshot" : backend.outputsReason === "no-devices" ? "outputs-none" : "outputs-unavailable")
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    color: root.mutedColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                }
                Repeater {
                    model: backend.outputsItems
                    SystemCard {
                        id: outputCard
                        required property var modelData
                        Layout.fillWidth: true
                        presentation: root
                        ColumnLayout {
                            anchors.fill: parent
                            Text {
                                objectName: "outputName-" + outputCard.modelData.id
                                Layout.fillWidth: true
                                text: outputCard.modelData.label + " — " + root.tr(outputCard.modelData.enabled ? "outputs-enabled" : "outputs-disabled")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.textColor
                                font.family: root.fontFamily
                                font.bold: true
                            }
                            Text {
                                objectName: "outputGeometry-" + outputCard.modelData.id
                                Layout.fillWidth: true
                                visible: outputCard.modelData.enabled
                                text: (outputCard.modelData.positionKnown ? root.tr("outputs-position").arg(outputCard.modelData.x).arg(outputCard.modelData.y) : root.tr("outputs-position-unknown")) + "\n"
                                    + (outputCard.modelData.scaleKnown ? root.tr("outputs-scale").arg((outputCard.modelData.scale256 / 256).toString()) : root.tr("outputs-scale-unknown")) + "\n"
                                    + root.tr(outputCard.modelData.transformKnown ? "outputs-transform-" + outputCard.modelData.transform : "outputs-transform-unknown") + "\n"
                                    + root.tr(outputCard.modelData.adaptiveSyncKnown ? outputCard.modelData.adaptiveSync ? "outputs-vrr-on" : "outputs-vrr-off" : "outputs-vrr-unknown")
                                    + (outputCard.modelData.currentModeKnown ? "" : "\n" + root.tr("outputs-current-unknown"))
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Text {
                                Layout.fillWidth: true
                                text: root.tr(outputCard.modelData.modes.length > 0 ? "outputs-modes" : "outputs-modes-unknown")
                                textFormat: Text.PlainText
                                wrapMode: Text.WordWrap
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 12
                            }
                            Repeater {
                                model: outputCard.modelData.modes
                                Text {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    text: root.outputModeLabel(modelData)
                                    textFormat: Text.PlainText
                                    wrapMode: Text.WordWrap
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                }
            }
        }
        Text {
            Layout.fillWidth: true
            text: root.tr(root.domain + "-scope")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.mutedColor
            font.family: root.fontFamily
            font.pixelSize: 11
        }
    }
}
