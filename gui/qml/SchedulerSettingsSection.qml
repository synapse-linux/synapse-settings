// SPDX-License-Identifier: MIT
// Presentation-only QML section for Kernel & sched_ext (scx_loader) management (K2/S1.4).
// Consumes bounded projections from SynapseSchedulerAdapter; planSha256 and ack remain
// private inside C++.
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "schedulerSettingsSection"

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

    readonly property var presetOptions: [
        { id: "balanced", title: qsTr("Balanced (scx_bpfland)"), desc: qsTr("General interactive desktop responsiveness") },
        { id: "lowlatency", title: qsTr("Low Latency (scx_lavd)"), desc: qsTr("Audio production, gaming, and low-jitter workloads") },
        { id: "throughput", title: qsTr("Throughput (scx_rusty)"), desc: qsTr("Batch compilation and heavy multi-core compute") },
        { id: "powersave", title: qsTr("Power Save (scx_bpfland)"), desc: qsTr("Battery-conscious laptop scheduling") },
        { id: "disabled", title: qsTr("Kernel Default (EEVDF)"), desc: qsTr("Disable sched_ext and return to upstream kernel EEVDF") }
    ]

    implicitWidth: 920
    implicitHeight: 640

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

            // Kernel & sched_ext Status Header
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: hdrRow.implicitHeight + 24
                radius: root.radius
                color: root.surfaceColor
                border.width: 1
                border.color: root.borderColor

                RowLayout {
                    id: hdrRow
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 12

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Text {
                            objectName: "schedulerHeaderTitle"
                            text: qsTr("Kernel & sched_ext Scheduler")
                            color: root.textColor
                            font.family: root.fontFamily
                            font.pixelSize: 16
                            font.bold: true
                        }

                        Text {
                            objectName: "schedulerKernelSummary"
                            text: root.adapter
                                  ? qsTr("Kernel: %1 (%2) | Variant: %3 | sched_ext: %4 | Active ops: %5")
                                        .arg(root.adapter.kernelRelease.length > 0 ? root.adapter.kernelRelease : "-")
                                        .arg(root.adapter.kernelLayerId.length > 0 ? root.adapter.kernelLayerId : "unmanaged")
                                        .arg(root.adapter.kernelVariant.length > 0 ? root.adapter.kernelVariant : "-")
                                        .arg(root.adapter.schedExtState.length > 0 ? root.adapter.schedExtState : "unknown")
                                        .arg(root.adapter.activeOps.length > 0 ? root.adapter.activeOps : "none")
                                  : ""
                            color: root.mutedColor
                            font.family: root.fontFamily
                            font.pixelSize: 12
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }

                    Button {
                        objectName: "schedulerRefreshButton"
                        text: qsTr("Refresh")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.refresh()
                    }
                }
            }

            // Diagnostic banner
            Rectangle {
                objectName: "schedulerDiagnosticBanner"
                Layout.fillWidth: true
                visible: Boolean(root.adapter && root.adapter.diagnostic.length > 0)
                implicitHeight: sdiag.implicitHeight + 16
                radius: root.radius
                color: "#2b1619"
                border.width: 1
                border.color: root.urgentColor

                Text {
                    id: sdiag
                    anchors.fill: parent
                    anchors.margins: 8
                    text: root.adapter ? root.adapter.diagnostic : ""
                    color: root.urgentColor
                    font.family: root.fontFamily
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
            }

            // Guarded Plan Confirmation Banner
            Rectangle {
                objectName: "schedulerPlanBar"
                Layout.fillWidth: true
                visible: Boolean(root.adapter && root.adapter.canApply)
                implicitHeight: splanRow.implicitHeight + 20
                radius: root.radius
                color: "#231f14"
                border.width: 1
                border.color: root.accentColor

                RowLayout {
                    id: splanRow
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 10

                    Text {
                        objectName: "schedulerPlanText"
                        Layout.fillWidth: true
                        text: root.adapter
                              ? qsTr("Pending scheduler switch: %1").arg(root.adapter.plannedPreset)
                              : ""
                        color: root.accentColor
                        font.family: root.fontFamily
                        font.pixelSize: 13
                        font.bold: true
                    }

                    Button {
                        objectName: "schedulerConfirmApplyButton"
                        text: qsTr("Confirm Apply")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.confirmApply()
                    }

                    Button {
                        objectName: "schedulerCancelPlanButton"
                        text: qsTr("Cancel")
                        font.family: root.fontFamily
                        onClicked: if (root.adapter) root.adapter.clearPlan()
                    }
                }
            }

            // Scheduler Presets
            Text {
                text: qsTr("Scheduler Presets (Active: %1)")
                          .arg(root.adapter && root.adapter.activePreset.length > 0 ? root.adapter.activePreset : "-")
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: 14
                font.bold: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: root.presetOptions

                    delegate: Rectangle {
                        id: presetCard
                        required property var modelData
                        objectName: "schedulerPresetCard_" + presetCard.modelData.id
                        readonly property bool isActive: Boolean(root.adapter && root.adapter.activePreset === presetCard.modelData.id)
                        Layout.fillWidth: true
                        implicitHeight: presetRow.implicitHeight + 18
                        radius: root.radius
                        color: root.surfaceColor
                        border.width: 1
                        border.color: presetCard.isActive ? root.okColor : root.borderColor

                        RowLayout {
                            id: presetRow
                            anchors.fill: parent
                            anchors.margins: 9
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2

                                Text {
                                    text: presetCard.modelData.title
                                    color: root.textColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 13
                                    font.bold: true
                                }

                                Text {
                                    text: presetCard.modelData.desc
                                    color: root.mutedColor
                                    font.family: root.fontFamily
                                    font.pixelSize: 11
                                    wrapMode: Text.WordWrap
                                    Layout.fillWidth: true
                                }
                            }

                            Button {
                                objectName: "schedulerSelectButton_" + presetCard.modelData.id
                                enabled: Boolean(root.adapter && root.adapter.scxLoaderAvailable && !presetCard.isActive)
                                text: presetCard.isActive ? qsTr("Active") : qsTr("Select")
                                font.family: root.fontFamily
                                onClicked: if (root.adapter) root.adapter.requestPlan(presetCard.modelData.id)
                            }
                        }
                    }
                }
            }
        }
    }
}
