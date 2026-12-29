// SPDX-License-Identifier: MIT
// Presentation-only QML section for per-session / per-shell isolated network connections.
// Consumes bounded typed projections from SynapseSessionNetworkAdapter only;
// never parses JSON, constructs argv, reads /proc, or accesses raw RFC 1929 credentials.
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "sessionNetworkSection"

    required property var adapter
    property color backgroundColor: "#111419"
    property color surfaceColor: "#181d26"
    property color surfaceHoverColor: "#202733"
    property color borderColor: "#2d3646"
    property color accentColor: "#d99b26"
    property color accentTextColor: "#111419"
    property color textColor: "#e6edf3"
    property color mutedColor: "#8b949e"
    property color okColor: "#2ea043"
    property color urgentColor: "#f85149"
    property string fontFamily: "monospace"
    property int radius: 8

    property string selectedCheckSession: ""
    property string checkHostInput: ""
    property var lastDestCheck: ({})

    implicitWidth: 920
    implicitHeight: 640

    function availabilityColor(avail: string): color {
        if (avail === "connected") return root.okColor
        if (avail === "disconnected") return root.accentColor
        return root.urgentColor
    }

    function runDestinationCheck(): void {
        if (!root.adapter || root.selectedCheckSession.length === 0 || root.checkHostInput.trim().length === 0)
            return
        root.lastDestCheck = root.adapter.checkDestination(root.selectedCheckSession, root.checkHostInput.trim(), 443)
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

            // Header bar: isolation scope + fail-closed status + refresh
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: headerRow.implicitHeight + 24
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                RowLayout {
                    id: headerRow
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            objectName: "sessionNetworkTitle"
                            text: qsTr("Per-Session Network Isolation")
                            color: root.textColor
                            font.family: root.fontFamily
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Text {
                            objectName: "sessionNetworkIsolationScope"
                            text: root.adapter && root.adapter.kernelEnforced
                                  ? qsTr("Fail-closed default | Kernel-enforced isolation active | Global routing untouched")
                                  : qsTr("Fail-closed default | Process/proxy guard active (Phase 1; netns/fwmark planned) | Global routing untouched")
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }

                    Button {
                        objectName: "sessionNetworkRefreshButton"
                        text: qsTr("Refresh")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.refresh()
                    }
                }
            }

            // Diagnostic banner when adapter reports an explicit error
            Rectangle {
                objectName: "sessionNetworkDiagnosticBanner"
                Layout.fillWidth: true
                visible: root.adapter && root.adapter.diagnostic.length > 0
                implicitHeight: diagText.implicitHeight + 16
                radius: root.radius
                color: "#2b1619"
                border.width: 1
                border.color: root.urgentColor

                Text {
                    id: diagText
                    anchors.fill: parent
                    anchors.margins: 8
                    text: root.adapter ? root.adapter.diagnostic : ""
                    color: root.urgentColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
            }

            // Active Per-Shell / Per-Window Isolated Sessions
            Text {
                text: qsTr("Isolated Shells & Windows (%1)").arg(root.adapter ? root.adapter.sessions.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                objectName: "sessionListColumn"
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter ? root.adapter.sessions : []

                    delegate: Rectangle {
                        id: sessionCard
                        required property var modelData
                        objectName: "sessionCard_" + sessionCard.modelData.sessionId
                        Layout.fillWidth: true
                        implicitHeight: sessionRow.implicitHeight + 20
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: sessionCard.modelData.admitted ? root.borderColor : root.urgentColor

                        RowLayout {
                            id: sessionRow
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 12

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 3

                                Text {
                                    text: sessionCard.modelData.windowId && sessionCard.modelData.windowId.length > 0
                                          ? sessionCard.modelData.sessionId + " (" + sessionCard.modelData.windowId + ")"
                                          : sessionCard.modelData.sessionId
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: qsTr("Profile: %1 [%2] | Availability: %3 | Reason: %4")
                                              .arg(sessionCard.modelData.profileId)
                                              .arg(sessionCard.modelData.profileKind)
                                              .arg(sessionCard.modelData.availability)
                                              .arg(sessionCard.modelData.reason)
                                    color: root.mutedColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }

                                Text {
                                    visible: Boolean(sessionCard.modelData.rfc1929UserHash && sessionCard.modelData.rfc1929UserHash.length > 0)
                                    text: qsTr("Tor IsolateSOCKSAuth token: %1 (ATYP=0x03 remote DNS)")
                                              .arg(sessionCard.modelData.rfc1929UserHash ? sessionCard.modelData.rfc1929UserHash : "")
                                    color: root.accentColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            Rectangle {
                                radius: 5
                                implicitWidth: stateBadgeText.implicitWidth + 16
                                implicitHeight: 26
                                color: sessionCard.modelData.admitted ? "#152b1f" : "#2d1619"
                                border.width: 1
                                border.color: sessionCard.modelData.admitted ? root.okColor : root.urgentColor

                                Text {
                                    id: stateBadgeText
                                    anchors.centerIn: parent
                                    text: sessionCard.modelData.admitted ? qsTr("ADMITTED") : qsTr("FAIL-CLOSED BLOCKED")
                                    color: sessionCard.modelData.admitted ? root.okColor : root.urgentColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }

                            Button {
                                objectName: "unassignButton_" + sessionCard.modelData.sessionId
                                text: qsTr("Unassign")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.unassignSession(sessionCard.modelData.sessionId)
                            }
                        }
                    }
                }
            }

            // Discovered Wireless Interfaces for Per-Session Pinning (Dual-WLAN)
            Text {
                visible: Boolean(root.adapter && root.adapter.wlanInterfaces && root.adapter.wlanInterfaces.length > 0)
                text: qsTr("Wireless Interfaces for Session Binding (%1)")
                          .arg(root.adapter && root.adapter.wlanInterfaces ? root.adapter.wlanInterfaces.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                objectName: "wlanInterfaceListColumn"
                visible: Boolean(root.adapter && root.adapter.wlanInterfaces && root.adapter.wlanInterfaces.length > 0)
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter && root.adapter.wlanInterfaces ? root.adapter.wlanInterfaces : []

                    delegate: Rectangle {
                        id: wlanCard
                        required property var modelData
                        objectName: "wlanCard_" + wlanCard.modelData.interface
                        Layout.fillWidth: true
                        implicitHeight: wlanRow.implicitHeight + 18
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: wlanCard.modelData.availability === "connected" ? root.okColor : root.borderColor

                        RowLayout {
                            id: wlanRow
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: wlanCard.modelData.interface + " [" + wlanCard.modelData.role + "]"
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: qsTr("Operstate: %1 | Availability: %2")
                                              .arg(wlanCard.modelData.operstate)
                                              .arg(wlanCard.modelData.availability)
                                    color: root.availabilityColor(wlanCard.modelData.availability)
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                }
                            }

                            Button {
                                objectName: "pinWlanProfileButton_" + wlanCard.modelData.interface
                                text: qsTr("Bind Profile")
                                font.family: root.fontFamily
                                onClicked: {
                                    if (root.adapter) {
                                        root.adapter.addWlanProfile(
                                            "wlan-" + wlanCard.modelData.interface,
                                            "WLAN " + wlanCard.modelData.interface,
                                            wlanCard.modelData.interface,
                                            ""
                                        )
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Configured Connection Profiles (Direct / VPN / Thunderbolt / Tor / WLAN)
            Text {
                text: qsTr("Connection Profiles (%1)").arg(root.adapter ? root.adapter.profiles.length : 0)
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                objectName: "profileListColumn"
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.adapter ? root.adapter.profiles : []

                    delegate: Rectangle {
                        id: profileCard
                        required property var modelData
                        objectName: "profileCard_" + profileCard.modelData.id
                        Layout.fillWidth: true
                        implicitHeight: profCol.implicitHeight + 20
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: root.borderColor

                        ColumnLayout {
                            id: profCol
                            anchors.fill: parent
                            anchors.margins: 10
                            spacing: 4

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                Text {
                                    text: profileCard.modelData.label + " (" + profileCard.modelData.id + ")"
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                    Layout.fillWidth: true
                                }

                                Text {
                                    text: "[" + profileCard.modelData.kind + "]"
                                    color: root.accentColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                    font.bold: true
                                }

                                Text {
                                    text: profileCard.modelData.availability
                                    color: root.availabilityColor(profileCard.modelData.availability)
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                    font.bold: true
                                }
                            }

                            Text {
                                text: qsTr("Reason: %1 | Mechanism: %2 | Fail-closed: %3")
                                          .arg(profileCard.modelData.reason)
                                          .arg(profileCard.modelData.isolationMechanism)
                                          .arg(profileCard.modelData.failClosed ? qsTr("on") : qsTr("off"))
                                color: root.mutedColor
                                font.family: root.fontFamily
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }

                            Text {
                                visible: profileCard.modelData.kind === "thunderbolt"
                                text: qsTr("Thunderbolt link-local only — physical proximity does not replace service authentication or pairing.")
                                color: root.accentColor
                                font.family: root.fontFamily
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }
                        }
                    }
                }
            }

            // Read-only Destination Policy Probe (verifies .onion exclusivity & LAN/mDNS blocking)
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: destCol.implicitHeight + 20
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                ColumnLayout {
                    id: destCol
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    Text {
                        text: qsTr("Destination Admission Check (.onion & LAN/mDNS Leak Guard)")
                        color: root.textColor
                        font.family: root.fontFamily
                        font.pixelSize: 13
                        font.bold: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        TextField {
                            objectName: "destSessionField"
                            placeholderText: qsTr("session-id")
                            text: root.selectedCheckSession
                            font.family: root.fontFamily
                            Layout.preferredWidth: 200
                            onTextChanged: root.selectedCheckSession = text
                        }

                        TextField {
                            objectName: "destHostField"
                            placeholderText: qsTr("host (e.g. example.onion or 192.168.1.1)")
                            text: root.checkHostInput
                            font.family: root.fontFamily
                            Layout.fillWidth: true
                            onTextChanged: root.checkHostInput = text
                        }

                        Button {
                            objectName: "destCheckButton"
                            text: qsTr("Check")
                            font.family: root.fontFamily
                            onClicked: root.runDestinationCheck()
                        }
                    }

                    Text {
                        objectName: "destCheckResultLabel"
                        visible: Boolean(root.lastDestCheck && root.lastDestCheck.reason)
                        text: root.lastDestCheck && root.lastDestCheck.reason
                              ? qsTr("Decision: %1 | Reason: %2 | DNS: %3")
                                    .arg(root.lastDestCheck.admitted ? qsTr("ADMITTED") : qsTr("BLOCKED"))
                                    .arg(root.lastDestCheck.reason)
                                    .arg(root.lastDestCheck.dnsMode ? root.lastDestCheck.dnsMode : "system")
                              : ""
                        color: root.lastDestCheck && root.lastDestCheck.admitted ? root.okColor : root.urgentColor
                        font.family: root.fontFamily
                        font.pixelSize: 12
                    }
                }
            }
        }
    }
}
