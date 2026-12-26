// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls.Basic as Controls
import Synapse.Settings.System 1.0

SystemCard {
    id: root
    required property BluetoothPairing controller
    visible: controller.status !== "idle"
    function tr(id) { return SystemStrings.text("synapse.settings.system." + id) }
    // TextField.clear() is an undoable edit; assigning text resets its history.
    function eraseInput() { input.text = "" }
    Connections {
        target: root.controller
        function onClearInput() { root.eraseInput() }
    }
    ColumnLayout {
        anchors.fill: parent
        Text {
            Layout.fillWidth: true
            text: root.controller.pending ? root.tr("pair-confirm").arg(root.controller.label)
                : root.tr("pair-" + root.controller.status)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.controller.uncertain ? root.presentation.urgentColor : root.presentation.textColor
            font.family: root.presentation.fontFamily
        }
        Text {
            Layout.fillWidth: true
            visible: !root.controller.pending && root.controller.label.length > 0
            text: root.controller.label
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.presentation.textColor
            font.family: root.presentation.fontFamily
            font.bold: true
        }
        Text {
            Layout.fillWidth: true
            visible: root.controller.promptKind !== "none"
            text: root.tr("pair-prompt-" + root.controller.promptKind)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.presentation.textColor
            font.family: root.presentation.fontFamily
        }
        Text {
            objectName: "pairDisplayCode"
            Layout.fillWidth: true
            text: root.controller.displayCode
            textFormat: Text.PlainText
            color: root.presentation.accentColor
            font.family: root.presentation.fontFamily
            font.pixelSize: 26
            font.bold: true
            visible: text.length > 0
        }
        Text {
            visible: root.controller.promptKind === "display-passkey"
            text: root.tr("pair-entered").arg(root.controller.entered)
            textFormat: Text.PlainText
            color: root.presentation.mutedColor
            font.family: root.presentation.fontFamily
        }
        Controls.TextField {
            id: input
            objectName: "pairSecretInput"
            Layout.fillWidth: true
            visible: root.controller.promptKind === "pin" || root.controller.promptKind === "passkey"
            enabled: root.controller.active && root.controller.busy && !root.controller.uncertain
            echoMode: TextInput.Password
            maximumLength: root.controller.promptKind === "passkey" ? 6 : 16
            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhHiddenText | Qt.ImhNoAutoUppercase
            font.family: root.presentation.fontFamily
            color: root.presentation.textColor
            selectionColor: root.presentation.accentColor
            selectedTextColor: root.presentation.onAccentColor
            background: Rectangle {
                color: root.presentation.backgroundColor
                border.color: input.activeFocus ? root.presentation.accentColor : root.presentation.borderColor
                radius: root.presentation.radius
            }
            Accessible.name: root.tr("pair-prompt-" + root.controller.promptKind)
            onVisibleChanged: { root.eraseInput(); if (visible) forceActiveFocus() }
            onEnabledChanged: if (!enabled) root.eraseInput()
            Component.onDestruction: root.eraseInput()
        }
        RowLayout {
            SystemButton {
                objectName: "pairConfirm"
                presentation: root.presentation
                visible: root.controller.pending
                text: root.tr("pair")
                emphasized: true
                enabled: root.controller.active && root.controller.pending && !root.controller.busy
                onPressed: root.controller.arm()
                onCanceled: root.controller.disarm()
                onClicked: root.controller.confirm()
            }
            SystemButton {
                objectName: "pairRespond"
                presentation: root.presentation
                visible: ["pin", "passkey", "confirmation"].indexOf(root.controller.promptKind) >= 0
                text: root.tr("confirm")
                emphasized: true
                enabled: root.controller.active && root.controller.busy && !root.controller.uncertain
                onPressed: root.controller.arm()
                onCanceled: root.controller.disarm()
                onClicked: { root.controller.respond(root.controller.promptKind === "confirmation" ? "" : input.text); root.eraseInput() }
            }
            SystemButton {
                objectName: "pairCancel"
                presentation: root.presentation
                visible: root.controller.busy || root.controller.pending
                text: root.tr("cancel")
                onClicked: { root.eraseInput(); root.controller.cancel() }
            }
        }
    }
}
