// SPDX-License-Identifier: MIT
// Presentation-only QML section for native NetworkManager control (Status, Devices,
// Wi-Fi, Saved Profiles & VPN). Retires GTK nm-connection-editor completely.
// Consumes bounded projections from SynapseNetworkAdapter; planSha256 and ack remain
// private inside C++; Wi-Fi passphrases are cleared immediately on submit/cancel.
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "networkSettingsSection"

    required property var adapter
    property color backgroundColor: "#111419"
    property color surfaceColor: "#181d26"
    property color borderColor: "#2d3646"
    property color accentColor: "#d99b26"
    property color textColor: "#e6edf3"
    property color mutedColor: "#8b949e"
    property color okColor: "#2ea043"
    property color urgentColor: "#f85149"
    property string fontFamily: "monospace"
    property int radius: 8

    implicitWidth: 920
    implicitHeight: 680

    function stateColor(st: string): color {
        if (st === "activated" || st === "connected-global" || st === "full") return root.okColor
        if (st === "connecting" || st === "limited" || st === "portal") return root.accentColor
        return root.mutedColor
    }

    function wifiDeviceList(): var {
        const out = []
        if (!root.adapter || !root.adapter.devices) return out
        const list = root.adapter.devices
        for (let i = 0; i < list.length; ++i) {
            if (list[i].kind === "wifi") out.push(list[i])
        }
        return out
    }

    Rectangle {
        anchors.fill: parent
        color: root.backgroundColor
    }

    ScrollView {
        anchors.fill: parent
        anchors.margins: 16
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: parent.width
            spacing: 14

            // Manager summary bar
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: mgrRow.implicitHeight + 24
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                RowLayout {
                    id: mgrRow
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            objectName: "networkHeaderTitle"
                            text: qsTr("Network")
                            color: root.textColor
                            font.family: root.fontFamily
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Text {
                            objectName: "networkManagerSummary"
                            text: root.adapter && root.adapter.available
                                  ? qsTr("NetworkManager %1 | State: %2 | Connectivity: %3")
                                        .arg(root.adapter.managerVersion)
                                        .arg(root.adapter.managerState)
                                        .arg(root.adapter.connectivity)
                                  : qsTr("NetworkManager unavailable (auto-start disabled)")
                            color: root.adapter && root.adapter.available ? root.mutedColor : root.urgentColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }

                    Button {
                        objectName: "dualWlanToggleButton"
                        enabled: Boolean(root.adapter && root.adapter.available && root.adapter.wirelessEnabled)
                        text: root.adapter && (root.adapter.virtualStaActive || root.adapter.wifiDeviceCount >= 2)
                              ? qsTr("Dual WLAN: ON")
                              : qsTr("Dual WLAN: OFF")
                        font.family: root.fontFamily
                        onClicked: {
                            if (root.adapter) {
                                const active = Boolean(root.adapter.virtualStaActive || root.adapter.wifiDeviceCount >= 2)
                                root.adapter.requestBoolPlan("dual-wlan-toggle", "dual-wlan", !active)
                            }
                        }
                    }

                    Button {
                        objectName: "wifiToggleButton"
                        enabled: Boolean(root.adapter && root.adapter.available && root.adapter.wirelessHardwareEnabled)
                        text: root.adapter && root.adapter.wirelessEnabled ? qsTr("Wi-Fi: ON") : qsTr("Wi-Fi: OFF")
                        font.family: root.fontFamily
                        onClicked: {
                            if (root.adapter) {
                                root.adapter.requestBoolPlan("wifi-toggle", "wireless", !root.adapter.wirelessEnabled)
                            }
                        }
                    }

                    Button {
                        objectName: "networkRefreshButton"
                        text: qsTr("Refresh")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.refresh()
                    }
                }
            }

            // Diagnostic banner
            Rectangle {
                objectName: "networkDiagnosticBanner"
                Layout.fillWidth: true
                visible: Boolean(root.adapter && root.adapter.diagnostic.length > 0)
                implicitHeight: diagLbl.implicitHeight + 16
                radius: root.radius
                color: "#2b1619"
                border.width: 1
                border.color: root.urgentColor

                Text {
                    id: diagLbl
                    anchors.fill: parent
                    anchors.margins: 8
                    text: root.adapter ? root.adapter.diagnostic : ""
                    color: root.urgentColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
            }

            // Guarded Plan Confirmation Bar (anti-TOCTOU planSha256 stays private inside C++)
            Rectangle {
                objectName: "networkPlanConfirmationBar"
                Layout.fillWidth: true
                visible: Boolean(root.adapter && root.adapter.canApply)
                implicitHeight: planCol.implicitHeight + 20
                radius: root.radius
                color: "#231f14"
                border.width: 1
                border.color: root.accentColor

                ColumnLayout {
                    id: planCol
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    Text {
                        objectName: "networkPlanSummary"
                        text: root.adapter
                              ? qsTr("Pending confirmation: %1 on %2")
                                    .arg(root.adapter.plannedAction)
                                    .arg(root.adapter.plannedTargetId)
                              : ""
                        color: root.accentColor
                        font.family: root.fontFamily
                        font.pixelSize: 13
                        font.bold: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        TextField {
                            id: secretField
                            objectName: "networkSecretField"
                            visible: Boolean(root.adapter && root.adapter.planRequiresSecret)
                            placeholderText: qsTr("Enter Wi-Fi passphrase (delivered via stdin pipe)")
                            echoMode: TextInput.Password
                            font.family: root.fontFamily
                            Layout.fillWidth: true
                        }

                        Item {
                            Layout.fillWidth: true
                            visible: !(root.adapter && root.adapter.planRequiresSecret)
                        }

                        Button {
                            objectName: "networkConfirmApplyButton"
                            text: qsTr("Confirm Apply")
                            font.family: root.fontFamily
                            enabled: Boolean(root.adapter && root.adapter.canApply
                                             && (!root.adapter.planRequiresSecret || secretField.text.length >= 8))
                            onClicked: {
                                if (!root.adapter) return
                                const pass = secretField.text
                                secretField.text = ""
                                root.adapter.confirmApply(pass)
                            }
                        }

                        Button {
                            objectName: "networkCancelPlanButton"
                            text: qsTr("Cancel")
                            font.family: root.fontFamily
                            onClicked: {
                                secretField.text = ""
                                if (root.adapter) root.adapter.clearPlan()
                            }
                        }
                    }
                }
            }

            // Devices (Ethernet, Wi-Fi, VPN, Bridge)
            Text {
                text: qsTr("Devices (%1)").arg(root.adapter ? root.adapter.devices.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter ? root.adapter.devices : []

                    delegate: Rectangle {
                        id: devCard
                        required property var modelData
                        objectName: "deviceCard_" + devCard.modelData.id
                        Layout.fillWidth: true
                        implicitHeight: devRow.implicitHeight + 18
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: root.borderColor

                        RowLayout {
                            id: devRow
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: devCard.modelData.interface + " [" + devCard.modelData.kind
                                          + (devCard.modelData.role ? " · " + devCard.modelData.role : "") + "]"
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: qsTr("State: %1 | IPv4: %2")
                                              .arg(devCard.modelData.state)
                                              .arg(devCard.modelData.ipv4 ? devCard.modelData.ipv4 : "-")
                                    color: root.stateColor(devCard.modelData.state)
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            Button {
                                objectName: "scanButton_" + devCard.modelData.id
                                visible: devCard.modelData.kind === "wifi"
                                text: qsTr("Scan")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestScan(devCard.modelData.id)
                            }

                            Button {
                                objectName: "disconnectButton_" + devCard.modelData.id
                                visible: devCard.modelData.state === "activated"
                                text: qsTr("Disconnect")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestPlan("disconnect-device", devCard.modelData.id)
                            }
                        }
                    }
                }
            }

            // Wi-Fi Access Points
            Text {
                text: qsTr("Wi-Fi Networks (%1)").arg(root.adapter ? root.adapter.wifiNetworks.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter ? root.adapter.wifiNetworks : []

                    delegate: Rectangle {
                        id: apCard
                        required property var modelData
                        objectName: "apCard_" + apCard.modelData.id
                        Layout.fillWidth: true
                        implicitHeight: apRow.implicitHeight + 18
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: apCard.modelData.active ? root.okColor : root.borderColor

                        RowLayout {
                            id: apRow
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: apCard.modelData.interface
                                          ? apCard.modelData.ssid + " [" + apCard.modelData.interface + "]"
                                          : apCard.modelData.ssid
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: qsTr("Signal: %1% | Security: %2%3")
                                              .arg(apCard.modelData.strength)
                                              .arg(apCard.modelData.secured ? qsTr("Protected") : qsTr("Open"))
                                              .arg(apCard.modelData.active ? qsTr(" | Connected") : "")
                                    color: apCard.modelData.active ? root.okColor : root.mutedColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            Button {
                                objectName: "connectApButton_" + apCard.modelData.id
                                visible: !apCard.modelData.active
                                text: qsTr("Connect")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestPlan("connect-wifi", apCard.modelData.id)
                            }
                        }
                    }
                }
            }

            // Saved Connection Profiles (Ethernet, Wi-Fi, VPN, WireGuard)
            Text {
                text: qsTr("Saved Profiles & VPN (%1)").arg(root.adapter ? root.adapter.profiles.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter ? root.adapter.profiles : []

                    delegate: Rectangle {
                        id: profCard
                        required property var modelData
                        objectName: "savedProfileCard_" + profCard.modelData.id
                        Layout.fillWidth: true
                        implicitHeight: profRow.implicitHeight + 18
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: profCard.modelData.active ? root.okColor : root.borderColor

                        RowLayout {
                            id: profRow
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 8

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: profCard.modelData.name + " [" + profCard.modelData.kind + "]"
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: qsTr("Active: %1 | Autoconnect: %2")
                                              .arg(profCard.modelData.active ? qsTr("yes") : qsTr("no"))
                                              .arg(profCard.modelData.autoconnect ? qsTr("on") : qsTr("off"))
                                    color: profCard.modelData.active ? root.okColor : root.mutedColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            Button {
                                objectName: "autoconnectButton_" + profCard.modelData.id
                                text: profCard.modelData.autoconnect ? qsTr("Autoconnect: ON") : qsTr("Autoconnect: OFF")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestBoolPlan("set-autoconnect", profCard.modelData.id, !profCard.modelData.autoconnect)
                            }

                            Repeater {
                                model: (!profCard.modelData.active && profCard.modelData.kind === "wifi"
                                        && root.wifiDeviceList().length >= 2)
                                       ? root.wifiDeviceList()
                                       : []

                                delegate: Button {
                                    id: connectWifiSlotBtn
                                    required property var modelData
                                    objectName: "connectProfileOn_" + profCard.modelData.id + "_" + connectWifiSlotBtn.modelData.interface
                                    text: qsTr("Connect (%1)").arg(connectWifiSlotBtn.modelData.interface)
                                    font.family: root.fontFamily
                                    onClicked: {
                                        if (root.adapter) {
                                            root.adapter.requestPlanOnDevice("connect-profile", profCard.modelData.id, connectWifiSlotBtn.modelData.id)
                                        }
                                    }
                                }
                            }

                            Button {
                                objectName: "connectProfileButton_" + profCard.modelData.id
                                visible: !profCard.modelData.active
                                         && !(profCard.modelData.kind === "wifi" && root.wifiDeviceList().length >= 2)
                                text: qsTr("Connect")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestPlan("connect-profile", profCard.modelData.id)
                            }

                            Button {
                                objectName: "forgetProfileButton_" + profCard.modelData.id
                                text: qsTr("Forget")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestPlan("forget-profile", profCard.modelData.id)
                            }
                        }
                    }
                }
            }
        }
    }
}
