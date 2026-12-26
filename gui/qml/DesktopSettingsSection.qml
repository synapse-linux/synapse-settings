// SPDX-License-Identifier: MIT
// Presentation-only QML section for S2 (Input, 64-Locale, Time), S3 (Workflow, DND,
// Default Apps), and S4 (Appearance & About). Consumes typed projections from
// SynapseDesktopAdapter; planSha256 and ack remain private inside C++.
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "desktopSettingsSection"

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

            // Header
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: hdr.implicitHeight + 24
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                RowLayout {
                    id: hdr
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            objectName: "desktopHeaderTitle"
                            text: qsTr("Desktop, Input, Locale & System Info")
                            color: root.textColor
                            font.family: root.fontFamily
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Text {
                            objectName: "desktopAboutSummary"
                            text: root.adapter
                                  ? qsTr("%1 | Kernel: %2 (%3) | Host: %4")
                                        .arg(root.adapter.osPrettyName)
                                        .arg(root.adapter.kernelRelease)
                                        .arg(root.adapter.arch)
                                        .arg(root.adapter.hostname)
                                  : ""
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }

                    Button {
                        objectName: "desktopRefreshButton"
                        text: qsTr("Refresh")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.refresh()
                    }
                }
            }

            // Guarded plan confirmation bar
            Rectangle {
                objectName: "desktopPlanBar"
                Layout.fillWidth: true
                visible: Boolean(root.adapter && root.adapter.canApply)
                implicitHeight: planRow.implicitHeight + 20
                radius: root.radius
                color: "#231f14"
                border.width: 1
                border.color: root.accentColor

                RowLayout {
                    id: planRow
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 10

                    Text {
                        objectName: "desktopPlanText"
                        Layout.fillWidth: true
                        text: root.adapter
                              ? qsTr("Pending preference change: %1 = %2")
                                    .arg(root.adapter.plannedKey)
                                    .arg(root.adapter.plannedValue)
                              : ""
                        color: root.accentColor
                        font.family: root.fontFamily
                        font.pixelSize: 13
                        font.bold: true
                    }

                    Button {
                        objectName: "desktopConfirmApplyButton"
                        text: qsTr("Confirm Apply")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.confirmApply()
                    }

                    Button {
                        objectName: "desktopCancelPlanButton"
                        text: qsTr("Cancel")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.clearPlan()
                    }
                }
            }

            // S2: Input, Locale (64 pinned) & Time
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: s2Col.implicitHeight + 20
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                ColumnLayout {
                    id: s2Col
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    Text {
                        text: qsTr("Input, Locale & Time")
                        color: root.textColor
                        font.family: root.fontFamily
                        font.pixelSize: 14
                        font.bold: true
                    }

                    Text {
                        text: root.adapter
                              ? qsTr("Keyboard: %1 (delay %2 ms, rate %3) | Locale: %4 (%5 pinned) | Timezone: %6")
                                    .arg(root.adapter.keyboardLayout)
                                    .arg(root.adapter.repeatDelayMs)
                                    .arg(root.adapter.repeatRate)
                                    .arg(root.adapter.locale)
                                    .arg(root.adapter.pinnedLocaleCount)
                                    .arg(root.adapter.timezone)
                              : ""
                        color: root.mutedColor
                        font.family: root.fontFamily
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Button {
                            objectName: "desktopLocaleEnButton"
                            text: qsTr("Locale: en_US")
                            font.family: root.fontFamily
                            onClicked: if (root.adapter) root.adapter.requestPlan("locale", "en_US")
                        }

                        Button {
                            objectName: "desktopLocaleItButton"
                            text: qsTr("Locale: it_IT")
                            font.family: root.fontFamily
                            onClicked: if (root.adapter) root.adapter.requestPlan("locale", "it_IT")
                        }

                        Button {
                            objectName: "desktopTapToggleButton"
                            text: root.adapter && root.adapter.touchpadTapToClick
                                  ? qsTr("Tap-to-Click: ON")
                                  : qsTr("Tap-to-Click: OFF")
                            font.family: root.fontFamily
                            onClicked: {
                                if (root.adapter) {
                                    root.adapter.requestPlan("touchpad.tapToClick",
                                                             root.adapter.touchpadTapToClick ? "false" : "true")
                                }
                            }
                        }

                        Button {
                            objectName: "desktopNtpToggleButton"
                            text: root.adapter && root.adapter.ntpEnabled
                                  ? qsTr("NTP: ON")
                                  : qsTr("NTP: OFF")
                            font.family: root.fontFamily
                            onClicked: {
                                if (root.adapter) {
                                    root.adapter.requestPlan("ntp", root.adapter.ntpEnabled ? "false" : "true")
                                }
                            }
                        }
                    }
                }
            }

            // S3: Notifications, DND & Default Applications
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: s3Col.implicitHeight + 20
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                ColumnLayout {
                    id: s3Col
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    Text {
                        text: qsTr("Notifications & Default Applications")
                        color: root.textColor
                        font.family: root.fontFamily
                        font.pixelSize: 14
                        font.bold: true
                    }

                    Text {
                        text: root.adapter
                              ? qsTr("Browser: %1 | Terminal: %2 | Files: %3")
                                    .arg(root.adapter.defaultBrowser)
                                    .arg(root.adapter.defaultTerminal)
                                    .arg(root.adapter.defaultFiles)
                              : ""
                        color: root.mutedColor
                        font.family: root.fontFamily
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Button {
                            objectName: "desktopDndToggleButton"
                            text: root.adapter && root.adapter.doNotDisturb
                                  ? qsTr("Do Not Disturb: ON")
                                  : qsTr("Do Not Disturb: OFF")
                            font.family: root.fontFamily
                            onClicked: {
                                if (root.adapter) {
                                    root.adapter.requestPlan("notifications.dnd",
                                                             root.adapter.doNotDisturb ? "false" : "true")
                                }
                            }
                        }

                        Button {
                            objectName: "desktopOsdToggleButton"
                            text: root.adapter && root.adapter.osdEnabled
                                  ? qsTr("OSD: ON")
                                  : qsTr("OSD: OFF")
                            font.family: root.fontFamily
                            onClicked: {
                                if (root.adapter) {
                                    root.adapter.requestPlan("notifications.osd",
                                                             root.adapter.osdEnabled ? "false" : "true")
                                }
                            }
                        }
                    }
                }
            }

            // S4: Appearance & Typography Policy
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: s4Col.implicitHeight + 20
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                ColumnLayout {
                    id: s4Col
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    Text {
                        text: qsTr("Appearance & Font Policy")
                        color: root.textColor
                        font.family: root.fontFamily
                        font.pixelSize: 14
                        font.bold: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Text {
                            Layout.fillWidth: true
                            text: root.adapter
                                  ? qsTr("Font policy: %1").arg(root.adapter.fontPolicy)
                                  : ""
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                        }

                        Button {
                            objectName: "desktopAnimToggleButton"
                            text: root.adapter && root.adapter.animationsEnabled
                                  ? qsTr("Animations: ON")
                                  : qsTr("Animations: OFF")
                            font.family: root.fontFamily
                            onClicked: {
                                if (root.adapter) {
                                    root.adapter.requestPlan("appearance.animations",
                                                             root.adapter.animationsEnabled ? "false" : "true")
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
