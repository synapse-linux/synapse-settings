// SPDX-License-Identifier: MIT
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: window
    objectName: "settingsAudioWindow"

    required property var backend
    required property var theme
    property var networkAdapter: null
    property var sessionNetworkAdapter: null
    property var schedulerAdapter: null
    property var desktopAdapter: null
    property string activeSection: "audio"

    width: 1020
    height: 720
    minimumWidth: 640
    minimumHeight: 480
    visible: true
    title: qsTr("Synapse Settings")
    color: theme.background
    font.family: "monospace"
    palette.window: theme.background
    palette.windowText: theme.text
    palette.base: theme.surface
    palette.alternateBase: theme.surfaceHover
    palette.text: theme.text
    palette.button: theme.surface
    palette.buttonText: theme.text
    palette.highlight: theme.accent
    palette.highlightedText: theme.onAccent
    palette.brightText: theme.urgent
    palette.mid: theme.border
    palette.dark: theme.border
    palette.light: theme.surfaceHover
    palette.placeholderText: theme.muted
    LayoutMirroring.enabled: Application.layoutDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true
    onClosing: close => {
        if (window.activeSection === "audio" && !audioSurface.requestHide())
            close.accepted = false
    }

    function selectSection(sectionId: string): void {
        window.activeSection = sectionId
        if (sectionId === "network" && window.networkAdapter)
            window.networkAdapter.refresh()
        else if (sectionId === "session" && window.sessionNetworkAdapter)
            window.sessionNetworkAdapter.refresh()
        else if (sectionId === "scheduler" && window.schedulerAdapter)
            window.schedulerAdapter.refresh()
        else if (sectionId === "desktop" && window.desktopAdapter)
            window.desktopAdapter.refresh()
    }

    header: Rectangle {
        objectName: "settingsAudioHeader"
        implicitHeight: 56
        color: window.theme.surface
        border.width: 1
        border.color: window.theme.border

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 18
            anchors.rightMargin: 18
            spacing: 8

            Rectangle {
                Layout.preferredWidth: 4
                Layout.preferredHeight: 24
                radius: 2
                color: window.theme.accent
            }

            Text {
                objectName: "settingsHeaderTitle"
                text: qsTr("Settings")
                color: window.theme.text
                font.family: window.font.family
                font.bold: true
                font.pixelSize: 18
                verticalAlignment: Text.AlignVCenter
            }

            Item { Layout.fillWidth: true }

            Button {
                objectName: "navAudioButton"
                text: qsTr("Audio")
                highlighted: window.activeSection === "audio"
                font.family: window.font.family
                onClicked: window.selectSection("audio")
            }

            Button {
                objectName: "navNetworkButton"
                text: qsTr("Network")
                highlighted: window.activeSection === "network"
                visible: window.networkAdapter !== null
                font.family: window.font.family
                onClicked: window.selectSection("network")
            }

            Button {
                objectName: "navSessionButton"
                text: qsTr("Sessions")
                highlighted: window.activeSection === "session"
                visible: window.sessionNetworkAdapter !== null
                font.family: window.font.family
                onClicked: window.selectSection("session")
            }

            Button {
                objectName: "navSchedulerButton"
                text: qsTr("Kernel")
                highlighted: window.activeSection === "scheduler"
                visible: window.schedulerAdapter !== null
                font.family: window.font.family
                onClicked: window.selectSection("scheduler")
            }

            Button {
                objectName: "navDesktopButton"
                text: qsTr("Desktop")
                highlighted: window.activeSection === "desktop"
                visible: window.desktopAdapter !== null
                font.family: window.font.family
                onClicked: window.selectSection("desktop")
            }
        }
    }

    Item {
        anchors.fill: parent

        AudioSettings {
            id: audioSurface
            objectName: "settingsAudioContent"
            anchors.fill: parent
            anchors.margins: 18
            visible: window.activeSection === "audio"
            backend: window.backend
            backgroundColor: window.theme.background
            surfaceColor: window.theme.surface
            surfaceHoverColor: window.theme.surfaceHover
            borderColor: window.theme.border
            accentColor: window.theme.accent
            textColor: window.theme.text
            mutedColor: window.theme.muted
            urgentColor: window.theme.urgent
            fontFamily: window.font.family
            radius: 8
            presentationSpacing: 8
        }

        NetworkSettingsSection {
            objectName: "settingsNetworkContent"
            anchors.fill: parent
            visible: window.activeSection === "network" && window.networkAdapter !== null
            adapter: window.networkAdapter
            backgroundColor: window.theme.background
            surfaceColor: window.theme.surface
            borderColor: window.theme.border
            accentColor: window.theme.accent
            textColor: window.theme.text
            mutedColor: window.theme.muted
            urgentColor: window.theme.urgent
            fontFamily: window.font.family
        }

        SessionNetworkSection {
            objectName: "settingsSessionContent"
            anchors.fill: parent
            visible: window.activeSection === "session" && window.sessionNetworkAdapter !== null
            adapter: window.sessionNetworkAdapter
            backgroundColor: window.theme.background
            surfaceColor: window.theme.surface
            surfaceHoverColor: window.theme.surfaceHover
            borderColor: window.theme.border
            accentColor: window.theme.accent
            textColor: window.theme.text
            mutedColor: window.theme.muted
            urgentColor: window.theme.urgent
            fontFamily: window.font.family
        }

        SchedulerSettingsSection {
            objectName: "settingsSchedulerContent"
            anchors.fill: parent
            visible: window.activeSection === "scheduler" && window.schedulerAdapter !== null
            adapter: window.schedulerAdapter
            backgroundColor: window.theme.background
            surfaceColor: window.theme.surface
            borderColor: window.theme.border
            accentColor: window.theme.accent
            textColor: window.theme.text
            mutedColor: window.theme.muted
            urgentColor: window.theme.urgent
            fontFamily: window.font.family
        }

        DesktopSettingsSection {
            objectName: "settingsDesktopContent"
            anchors.fill: parent
            visible: window.activeSection === "desktop" && window.desktopAdapter !== null
            adapter: window.desktopAdapter
            backgroundColor: window.theme.background
            surfaceColor: window.theme.surface
            borderColor: window.theme.border
            accentColor: window.theme.accent
            textColor: window.theme.text
            mutedColor: window.theme.muted
            urgentColor: window.theme.urgent
            fontFamily: window.font.family
        }
    }
}
